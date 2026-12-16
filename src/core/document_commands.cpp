#include "quesail/document_commands.hpp"
#include "quesail/i18n.hpp"
#include "quesail/catalog.hpp"
#include "quesail/types.hpp"
#include <QDateTime>
#include <QJsonDocument>
#include <QJsonArray>
#include <QRegularExpression>
#include <QTimeZone>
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
        out.error = quesail::trText(QStringLiteral("MongoDB 命令 JSON 无效 · %1")).arg(error.errorString());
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
        out.error = quesail::trText(QStringLiteral("%1 需要集合名")).arg(out.name);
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
        out = quesail::trText(QStringLiteral("%1\n... [JSON 预览已达上限]")).arg(QString::fromUtf8(outBytes.constData(), end));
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
    flat.columnTypes.reserve(fields.size());
    for (int i = 0; i < fields.size(); ++i)
        flat.columnTypes.append(QStringLiteral("BSON"));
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

namespace {

bool validateMongoExtendedJsonTree(const QJsonValue& val, QString* error) {
    if (val.isArray()) {
        const QJsonArray arr = val.toArray();
        for (const QJsonValue& item : arr) {
            if (!validateMongoExtendedJsonTree(item, error))
                return false;
        }
        return true;
    }
    if (!val.isObject())
        return true;

    const QJsonObject obj = val.toObject();
    if (obj.size() == 1 && obj.contains(QStringLiteral("$oid"))) {
        const QString oid = obj.value(QStringLiteral("$oid")).toString();
        static const QRegularExpression oidHexRe(QStringLiteral(R"(^[0-9a-fA-F]{24}$)"));
        if (!obj.value(QStringLiteral("$oid")).isString() || !oidHexRe.match(oid).hasMatch()) {
            if (error)
                *error = QStringLiteral("MongoDB $oid 扩展类型必须是 24 位十六进制字符串。");
            return false;
        }
        return true;
    }
    if (obj.size() == 1 && obj.contains(QStringLiteral("buffer")) && obj.value(QStringLiteral("buffer")).isObject()) {
        const QJsonObject buf = obj.value(QStringLiteral("buffer")).toObject();
        if (buf.contains(QStringLiteral("0")) && buf.contains(QStringLiteral("11"))) {
            if (error)
                *error = QStringLiteral("检测到损坏的 ObjectId 字节缓冲区对象，请改用 {\"$oid\": \"<24位hex>\"}。");
            return false;
        }
    }
    for (auto it = obj.constBegin(); it != obj.constEnd(); ++it) {
        if (!validateMongoExtendedJsonTree(it.value(), error))
            return false;
    }
    return true;
}

} // namespace

MongoEditedCellValue parseMongoEditedCellValue(const QString& rawText,
                                               bool expectStructured) {
    MongoEditedCellValue res;
    const QString trimmed = rawText.trimmed();
    const bool looksJson = trimmed.startsWith(QLatin1Char('[')) || trimmed.startsWith(QLatin1Char('{'));
    if (!expectStructured && !looksJson) {
        res.valid = true;
        res.isStructuredJson = false;
        res.value = QJsonValue(rawText);
        return res;
    }

    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(trimmed.toUtf8(), &err);
    if (err.error != QJsonParseError::NoError || (!doc.isObject() && !doc.isArray())) {
        if (expectStructured) {
            res.valid = false;
            res.error = quesail::trText(QStringLiteral("JSON 格式无效：%1")).arg(err.errorString());
            return res;
        }
        res.valid = true;
        res.isStructuredJson = false;
        res.value = QJsonValue(rawText);
        return res;
    }

    const QJsonValue rootVal = doc.isArray() ? QJsonValue(doc.array()) : QJsonValue(doc.object());
    if (!validateMongoExtendedJsonTree(rootVal, &res.error)) {
        res.valid = false;
        res.isStructuredJson = true;
        return res;
    }

    res.valid = true;
    res.isStructuredJson = true;
    res.value = rootVal;
    return res;
}

MongoTunnelRewriteResult rewriteMongoUriForSshTunnel(const QString& rawUri,
                                                     const QString& localTunnelHost,
                                                     int localTunnelPort,
                                                     bool forceDirectConnection) {
    MongoTunnelRewriteResult out;
    const QString host = localTunnelHost.trimmed();
    if (host.isEmpty() || localTunnelPort < 1 || localTunnelPort > 65535) {
        out.warning = QStringLiteral("SSH 本地转发主机或端口无效。");
        return out;
    }

    QString body = rawUri.trimmed();
    bool wasSrv = false;
    if (body.startsWith(QLatin1String("mongodb+srv://"), Qt::CaseInsensitive)) {
        body = body.mid(14);
        wasSrv = true;
    } else if (body.startsWith(QLatin1String("mongodb://"), Qt::CaseInsensitive)) {
        body = body.mid(10);
    } else {
        out.warning = QStringLiteral("仅支持 mongodb:// 或 mongodb+srv:// 连接 URI。");
        return out;
    }

    const int qPos = body.indexOf(QLatin1Char('?'));
    QString queryPart = qPos >= 0 ? body.mid(qPos + 1) : QString{};
    if (qPos >= 0)
        body = body.left(qPos);

    const int slashPos = body.indexOf(QLatin1Char('/'));
    const QString authority = slashPos >= 0 ? body.left(slashPos) : body;
    const QString path = slashPos >= 0 ? body.mid(slashPos) : QStringLiteral("/");

    QString username;
    bool strippedPassword = false;
    const int atPos = authority.lastIndexOf(QLatin1Char('@'));
    if (atPos >= 0) {
        const QString userInfo = authority.left(atPos);
        const int colonPos = userInfo.indexOf(QLatin1Char(':'));
        if (colonPos >= 0) {
            username = QUrl::fromPercentEncoding(userInfo.left(colonPos).toUtf8());
            if (!userInfo.mid(colonPos + 1).isEmpty())
                strippedPassword = true;
        } else {
            username = QUrl::fromPercentEncoding(userInfo.toUtf8());
        }
    }

    const QString hostAuthority =
        (host.contains(QLatin1Char(':')) && !host.startsWith(QLatin1Char('[')))
            ? QStringLiteral("[%1]:%2").arg(host).arg(localTunnelPort)
            : QStringLiteral("%1:%2").arg(host).arg(localTunnelPort);

    QString userPrefix;
    if (!username.isEmpty())
        userPrefix = QString::fromUtf8(QUrl::toPercentEncoding(username)) + QLatin1Char('@');

    QUrlQuery query(queryPart);
    if (forceDirectConnection) {
        query.removeAllQueryItems(QStringLiteral("replicaSet"));
        query.removeAllQueryItems(QStringLiteral("loadBalanced"));
        query.removeAllQueryItems(QStringLiteral("directConnection"));
        query.addQueryItem(QStringLiteral("directConnection"), QStringLiteral("true"));
        out.forcedDirectConnection = true;
    }

    const QString encodedQuery = query.toString(QUrl::FullyEncoded);
    out.rewrittenUri = QStringLiteral("mongodb://%1%2%3%4")
                           .arg(userPrefix, hostAuthority, path.isEmpty() ? QStringLiteral("/") : path,
                                encodedQuery.isEmpty() ? QString{} : (QLatin1Char('?') + encodedQuery));
    out.valid = true;

    QStringList notes;
    if (wasSrv)
        notes << QStringLiteral("已将 mongodb+srv:// 转换为隧道单点 mongodb://");
    if (strippedPassword)
        notes << QStringLiteral("已移除内嵌密码，请由独立凭据存储提供");
    if (out.forcedDirectConnection)
        notes << QStringLiteral("已启用 directConnection=true 以避免通过内网副本集主机名重连");
    out.warning = notes.join(QStringLiteral("；"));
    return out;
}

DocumentDbIamValidation buildDocumentDbIamQuery(const DocumentDbIamOptions& options) {
    DocumentDbIamValidation res;
    if (!options.tlsEnabled) {
        res.error = QStringLiteral("AWS DocumentDB IAM（MONGODB-AWS）必须启用 TLS 加密连接。");
        return res;
    }

    const QString ca = options.tlsCaFile.trimmed();
    if (!ca.isEmpty()) {
        if (ca.contains(QChar(0)) || ca.contains(QLatin1Char('\r')) || ca.contains(QLatin1Char('\n')) ||
            ca.split(QLatin1Char('/'), Qt::SkipEmptyParts).contains(QStringLiteral(".."))) {
            res.error = QStringLiteral("TLS CA 证书文件路径无效。");
            return res;
        }
    }

    QUrlQuery query;
    query.addQueryItem(QStringLiteral("authSource"), QStringLiteral("$external"));
    query.addQueryItem(QStringLiteral("authMechanism"), QStringLiteral("MONGODB-AWS"));
    query.addQueryItem(QStringLiteral("tls"), QStringLiteral("true"));
    query.addQueryItem(QStringLiteral("retryWrites"),
                       options.retryWrites ? QStringLiteral("true") : QStringLiteral("false"));
    if (!ca.isEmpty())
        query.addQueryItem(QStringLiteral("tlsCAFile"), ca);

    res.valid = true;
    res.queryString = query.toString(QUrl::FullyEncoded);
    res.queryString.replace(QLatin1String("authSource=$external"), QLatin1String("authSource=%24external"));
    return res;
}

std::optional<QString> decodeMongoBinaryUuidBase64(const QString& base64Data, int binarySubtype) {
    const QByteArray raw = QByteArray::fromBase64(base64Data.trimmed().toLatin1());
    if (raw.size() != 16)
        return std::nullopt;

    QByteArray ordered = raw;
    if (binarySubtype == 3) {
        // Subtype 3 legacy mixed-endian / C# GUID layout first 3 segments if desired, or canonical hex display
        char *buf = ordered.data();
        std::swap(buf[0], buf[3]);
        std::swap(buf[1], buf[2]);
        std::swap(buf[4], buf[5]);
        std::swap(buf[6], buf[7]);
    }
    const QByteArray hex = ordered.toHex();
    return QString::fromLatin1(
        hex.mid(0, 8) + '-' + hex.mid(8, 4) + '-' + hex.mid(12, 4) + '-' +
        hex.mid(16, 4) + '-' + hex.mid(20, 12));
}

QString formatMongoExtendedJsonForDisplay(const QJsonValue& val, bool pretty, int maxOutputBytes) {
    auto transform = [&](auto& self, const QJsonValue& v, int depth) -> QJsonValue {
        if (depth > 32)
            return v;
        if (v.isArray()) {
            QJsonArray out;
            const QJsonArray arr = v.toArray();
            for (const QJsonValue& item : arr)
                out.append(self(self, item, depth + 1));
            return out;
        }
        if (!v.isObject())
            return v;

        const QJsonObject obj = v.toObject();
        if (obj.size() == 1 && obj.contains(QStringLiteral("$oid"))) {
            return QStringLiteral("ObjectId(%1)").arg(obj.value(QStringLiteral("$oid")).toString());
        }
        if (obj.size() == 1 && obj.contains(QStringLiteral("$binary"))) {
            const QJsonObject bin = obj.value(QStringLiteral("$binary")).toObject();
            const QString b64 = bin.value(QStringLiteral("base64")).toString();
            bool okSub = false;
            const int sub = bin.value(QStringLiteral("subType")).toString().toInt(&okSub, 16);
            if (okSub && (sub == 3 || sub == 4)) {
                if (const auto uuid = decodeMongoBinaryUuidBase64(b64, sub))
                    return *uuid;
            }
        }
        if (obj.size() == 1 && obj.contains(QStringLiteral("$date"))) {
            const QJsonValue dVal = obj.value(QStringLiteral("$date"));
            if (dVal.isString())
                return dVal;
            qint64 ms = 0;
            bool okMs = false;
            if (dVal.isObject() && dVal.toObject().contains(QStringLiteral("$numberLong"))) {
                ms = dVal.toObject().value(QStringLiteral("$numberLong")).toString().toLongLong(&okMs);
            } else if (dVal.isDouble()) {
                ms = qint64(dVal.toDouble());
                okMs = true;
            }
            if (okMs)
                return QDateTime::fromMSecsSinceEpoch(ms, QTimeZone::utc()).toString(Qt::ISODateWithMs);
        }

        QJsonObject out;
        for (auto it = obj.constBegin(); it != obj.constEnd(); ++it)
            out.insert(it.key(), self(self, it.value(), depth + 1));
        return out;
    };

    const QJsonValue normalized = transform(transform, val, 0);
    QByteArray encoded;
    if (normalized.isObject()) {
        encoded = QJsonDocument(normalized.toObject())
                      .toJson(pretty ? QJsonDocument::Indented : QJsonDocument::Compact);
    } else if (normalized.isArray()) {
        encoded = QJsonDocument(normalized.toArray())
                      .toJson(pretty ? QJsonDocument::Indented : QJsonDocument::Compact);
    } else {
        encoded = normalized.toVariant().toString().toUtf8();
    }

    const int cap = qBound(256, maxOutputBytes, 4 * 1024 * 1024);
    if (encoded.size() > cap)
        return QString::fromUtf8(encoded.left(cap)) + QStringLiteral("\n...[truncated]");
    return QString::fromUtf8(encoded);
}

QString chooseMongoCollectionCountStrategy(const QString& filterJson,
                                           qint64 estimatedDocs,
                                           bool legacyMongo3x) {
    QString compact = filterJson.trimmed();
    compact.remove(QLatin1Char(' '));
    compact.remove(QLatin1Char('\t'));
    compact.remove(QLatin1Char('\r'));
    compact.remove(QLatin1Char('\n'));

    const bool emptyFilter = compact.isEmpty() || compact == QLatin1String("{}");
    if (!emptyFilter)
        return QStringLiteral("countDocuments");
    if (legacyMongo3x)
        return QStringLiteral("fastMetadataCount");
    if (estimatedDocs >= 100000)
        return QStringLiteral("estimatedDocumentCount");
    return QStringLiteral("countDocuments");
}

QString normalizeMongoShellQueryToExtendedJson(const QString& shellExpr) {
    QString out = shellExpr.trimmed();
    if (out.isEmpty())
        return {};

    static const QRegularExpression kObjectIdRe(
        QStringLiteral("\\bObjectId\\(\\s*['\"]([0-9A-Fa-f]{24})['\"]\\s*\\)"));
    out.replace(kObjectIdRe, QStringLiteral("{\"$oid\":\"\\1\"}"));

    static const QRegularExpression kIsoDateRe(
        QStringLiteral("\\bISODate\\(\\s*['\"]([^'\"]+)['\"]\\s*\\)"));
    out.replace(kIsoDateRe, QStringLiteral("{\"$date\":\"\\1\"}"));

    static const QRegularExpression kNumberLongQuotedRe(
        QStringLiteral("\\bNumberLong\\(\\s*['\"]([+-]?\\d+)['\"]\\s*\\)"));
    out.replace(kNumberLongQuotedRe, QStringLiteral("{\"$numberLong\":\"\\1\"}"));

    static const QRegularExpression kNumberLongBareRe(
        QStringLiteral("\\bNumberLong\\(\\s*([+-]?\\d+)\\s*\\)"));
    out.replace(kNumberLongBareRe, QStringLiteral("{\"$numberLong\":\"\\1\"}"));

    static const QRegularExpression kUnquotedKeyRe(
        QStringLiteral("([\\{,]\\s*)([A-Za-z_][A-Za-z0-9_$.-]*)\\s*:"));
    out.replace(kUnquotedKeyRe, QStringLiteral("\\1\"\\2\":"));
    return out;
}

int computeBoundedMongoSchemaSampleSize(qint64 collectionDocs, int requestedSample) {
    if (collectionDocs <= 0)
        return 0;
    const int capped = qBound(10, requestedSample, 500);
    return int(qMin<qint64>(collectionDocs, capped));
}

QString formatMongoDocumentAsInsertOneSql(const QString& collectionName,
                                          const QString& canonicalJsonDoc) {
    QString col = collectionName.trimmed();
    if (col.isEmpty())
        return {};
    col.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
    col.replace(QLatin1Char('"'), QStringLiteral("\\\""));
    const QString body = canonicalJsonDoc.trimmed().isEmpty()
                             ? QStringLiteral("{}")
                             : canonicalJsonDoc.trimmed();
    return QStringLiteral("db.getCollection(\"%1\").insertOne(%2);").arg(col, body);
}

CliNoSqlUriLaunch parseCliNoSqlConnectionUri(const QString& rawUri) {
    CliNoSqlUriLaunch out;
    const QUrl url = QUrl::fromUserInput(rawUri.trimmed());
    if (!url.isValid())
        return out;

    const QString scheme = url.scheme().toLower();
    if (scheme == QLatin1String("mongodb") || scheme == QLatin1String("mongodb+srv")) {
        out.kind = DatabaseKind::MongoDb;
        out.port = (url.port() > 0) ? url.port() : 27017;
    } else if (scheme == QLatin1String("redis") || scheme == QLatin1String("rediss")) {
        out.kind = DatabaseKind::Redis;
        out.port = (url.port() > 0) ? url.port() : 6379;
    } else {
        return out;
    }

    const QString host = url.host().trimmed();
    if (host.isEmpty())
        return out;
    out.valid = true;
    out.host = host;
    QString path = url.path();
    while (path.startsWith(QLatin1Char('/')))
        path.remove(0, 1);
    const int slashIdx = path.indexOf(QLatin1Char('/'));
    out.database = (slashIdx >= 0) ? path.left(slashIdx) : path;

    QUrl safeUrl = url;
    safeUrl.setUserInfo(QString());
    out.sanitizedDisplayUri = safeUrl.toString(QUrl::FullyEncoded);
    return out;
}

QJsonObject buildMongoInsertCommand(const QString& collection,
                                    const QJsonArray& documents,
                                    bool legacyMongo34Compat) {
    const QString coll = collection.trimmed();
    if (coll.isEmpty() || coll.contains(QChar::Null))
        return {};
    QJsonObject cmd;
    cmd.insert(QStringLiteral("insert"), coll);
    cmd.insert(QStringLiteral("documents"), documents);
    cmd.insert(QStringLiteral("ordered"), true);
    if (!legacyMongo34Compat)
        cmd.insert(QStringLiteral("bypassDocumentValidation"), false);
    return cmd;
}

QJsonObject buildMongoArrayFieldUpdateDoc(const QString& fieldPath,
                                          const QJsonArray& newElements,
                                          const QString& mode) {
    const QString field = fieldPath.trimmed();
    if (field.isEmpty() || field.contains(QChar::Null))
        return {};
    const QString m = mode.trimmed().toLower();
    QJsonObject out;
    if (m == QLatin1String("push")) {
        QJsonObject eachObj;
        eachObj.insert(QStringLiteral("$each"), newElements);
        QJsonObject pushBody;
        pushBody.insert(field, eachObj);
        out.insert(QStringLiteral("$push"), pushBody);
    } else if (m == QLatin1String("pullall")) {
        QJsonObject pullBody;
        pullBody.insert(field, newElements);
        out.insert(QStringLiteral("$pullAll"), pullBody);
    } else {
        QJsonObject setBody;
        setBody.insert(field, newElements);
        out.insert(QStringLiteral("$set"), setBody);
    }
    return out;
}

QString formatMongoDocumentAsInsertOneSnippet(const QString& collection,
                                              const QJsonObject& doc,
                                              bool includeId) {
    QString coll = collection.trimmed();
    if (coll.isEmpty() || coll.contains(QChar::Null))
        return {};
    QJsonObject cleanDoc = doc;
    if (!includeId)
        cleanDoc.remove(QStringLiteral("_id"));
    coll.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
    coll.replace(QLatin1Char('"'), QStringLiteral("\\\""));
    const QString json = QString::fromUtf8(QJsonDocument(cleanDoc).toJson(QJsonDocument::Compact));
    return QStringLiteral("db.getCollection(\"%1\").insertOne(%2);").arg(coll, json);
}

namespace {
QStringList parseSimpleCsvRow(const QString& line) {
    QStringList out;
    QString cur;
    bool inQ = false;
    for (int i = 0; i < line.size(); ++i) {
        const QChar c = line.at(i);
        if (c == QLatin1Char('"')) {
            if (inQ && i + 1 < line.size() && line.at(i + 1) == QLatin1Char('"')) {
                cur.append(QLatin1Char('"'));
                ++i;
            } else {
                inQ = !inQ;
            }
        } else if (c == QLatin1Char(',') && !inQ) {
            out.append(cur);
            cur.clear();
        } else {
            cur.append(c);
        }
    }
    out.append(cur);
    return out;
}
} // namespace

QJsonArray parseCsvToMongoDocuments(const QString& csvContent, bool inferScalarTypes) {
    QJsonArray docs;
    QString norm = csvContent;
    norm.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    norm.replace(QLatin1Char('\r'), QLatin1Char('\n'));
    const QStringList lines = norm.split(QLatin1Char('\n'));
    QStringList headers;
    for (const QString& ln : lines) {
        if (ln.trimmed().isEmpty())
            continue;
        const QStringList fields = parseSimpleCsvRow(ln);
        if (headers.isEmpty()) {
            headers = fields;
            continue;
        }
        QJsonObject obj;
        for (int c = 0; c < headers.size(); ++c) {
            const QString key = headers.at(c).trimmed();
            if (key.isEmpty())
                continue;
            const QString raw = (c < fields.size()) ? fields.at(c) : QString();
            if (!inferScalarTypes) {
                obj.insert(key, raw);
                continue;
            }
            const QString tr = raw.trimmed();
            if (tr.compare(QLatin1String("null"), Qt::CaseInsensitive) == 0) {
                obj.insert(key, QJsonValue(QJsonValue::Null));
            } else if (tr.compare(QLatin1String("true"), Qt::CaseInsensitive) == 0) {
                obj.insert(key, true);
            } else if (tr.compare(QLatin1String("false"), Qt::CaseInsensitive) == 0) {
                obj.insert(key, false);
            } else {
                bool okInt = false;
                const qint64 iv = tr.toLongLong(&okInt);
                if (okInt && !tr.isEmpty()) {
                    obj.insert(key, iv);
                } else {
                    bool okDbl = false;
                    const double dv = tr.toDouble(&okDbl);
                    if (okDbl && !tr.isEmpty() && tr.contains(QLatin1Char('.')))
                        obj.insert(key, dv);
                    else
                        obj.insert(key, raw);
                }
            }
        }
        docs.append(obj);
    }
    return docs;
}

QString formatMongoLegacyUuidBinarySubtype3(const QByteArray& raw16Bytes) {
    if (raw16Bytes.size() != 16)
        return {};
    // Legacy BSON subtype 3 UUID stores little-endian first 3 groups on Java/C# clients.
    QByteArray reordered;
    reordered.reserve(16);
    reordered.append(raw16Bytes.at(3));
    reordered.append(raw16Bytes.at(2));
    reordered.append(raw16Bytes.at(1));
    reordered.append(raw16Bytes.at(0));
    reordered.append(raw16Bytes.at(5));
    reordered.append(raw16Bytes.at(4));
    reordered.append(raw16Bytes.at(7));
    reordered.append(raw16Bytes.at(6));
    reordered.append(raw16Bytes.mid(8, 8));
    const QString hex = QString::fromLatin1(reordered.toHex()).toLower();
    return QStringLiteral("%1-%2-%3-%4-%5")
        .arg(hex.mid(0, 8), hex.mid(8, 4), hex.mid(12, 4), hex.mid(16, 4), hex.mid(20, 12));
}

ParsedMongoConnectionUri parseDetailedMongoConnectionUri(const QString& uri) {
    ParsedMongoConnectionUri out;
    const QString raw = uri.trimmed();
    if (raw.isEmpty()) {
        out.error = QStringLiteral("MongoDB 连接 URI 不能为空。");
        return out;
    }
    const bool isSrv = raw.startsWith(QLatin1String("mongodb+srv://"), Qt::CaseInsensitive);
    const bool isStd = raw.startsWith(QLatin1String("mongodb://"), Qt::CaseInsensitive);
    if (!isSrv && !isStd) {
        out.error = QStringLiteral("MongoDB URI 必须以 mongodb:// 或 mongodb+srv:// 开头。");
        return out;
    }
    out.srv = isSrv;
    const QString rest = raw.mid(isSrv ? 14 : 10);
    const int qIdx = rest.indexOf(QLatin1Char('?'));
    const QString beforeQuery = (qIdx >= 0) ? rest.left(qIdx) : rest;
    const QString queryString = (qIdx >= 0) ? rest.mid(qIdx + 1) : QString();
    const int atIdx = beforeQuery.indexOf(QLatin1Char('@'));
    const QString hostAndDb = (atIdx >= 0) ? beforeQuery.mid(atIdx + 1) : beforeQuery;
    const int slashIdx = hostAndDb.indexOf(QLatin1Char('/'));
    const QString hostsPart = (slashIdx >= 0) ? hostAndDb.left(slashIdx) : hostAndDb;
    out.database = (slashIdx >= 0) ? QUrl::fromPercentEncoding(hostAndDb.mid(slashIdx + 1).toUtf8()).trimmed() : QString();
    for (QString h : hostsPart.split(QLatin1Char(','), Qt::SkipEmptyParts)) {
        h = h.trimmed();
        if (!h.isEmpty())
            out.hosts << h;
    }
    if (out.hosts.isEmpty()) {
        out.error = QStringLiteral("MongoDB URI 缺少主机地址。");
        return out;
    }
    if (!queryString.isEmpty()) {
        const QUrlQuery q(queryString);
        const auto items = q.queryItems(QUrl::FullyDecoded);
        for (const auto& item : items) {
            if (item.first.compare(QLatin1String("replicaSet"), Qt::CaseInsensitive) == 0)
                out.replicaSet = item.second;
            else if (item.first.compare(QLatin1String("authSource"), Qt::CaseInsensitive) == 0)
                out.authSource = item.second;
            else if (item.first.compare(QLatin1String("tls"), Qt::CaseInsensitive) == 0 ||
                     item.first.compare(QLatin1String("ssl"), Qt::CaseInsensitive) == 0) {
                out.tls = (item.second.compare(QLatin1String("true"), Qt::CaseInsensitive) == 0 ||
                           item.second == QLatin1String("1"));
            }
        }
    }
    out.valid = true;
    return out;
}

MongoShellStatementInfo analyzeMongoShellStatement(const QString& script,
                                                   int serverMajorVersion,
                                                   int serverMinorVersion) {
    MongoShellStatementInfo info;
    const QString s = script.trimmed();
    static const QRegularExpression re(
        QStringLiteral("^db\\.(?:getCollection\\(['\"]([^'\"]+)['\"]\\)|([A-Za-z0-9_$-]+))\\.([A-Za-z0-9_]+)\\s*\\((.*)\\)\\s*;?$"),
        QRegularExpression::DotMatchesEverythingOption);
    const QRegularExpressionMatch m = re.match(s);
    if (!m.hasMatch())
        return info;
    info.recognized = true;
    info.collection = !m.captured(1).isEmpty() ? m.captured(1) : m.captured(2);
    info.operation = m.captured(3).trimmed();
    const QString opLower = info.operation.toLower();
    info.mutates = (opLower.startsWith(QLatin1String("insert")) ||
                    opLower.startsWith(QLatin1String("update")) ||
                    opLower.startsWith(QLatin1String("delete")) ||
                    opLower.startsWith(QLatin1String("remove")) ||
                    opLower.startsWith(QLatin1String("replace")) ||
                    opLower.startsWith(QLatin1String("createindex")) ||
                    opLower.startsWith(QLatin1String("drop")));
    const bool legacyCountOnly = (serverMajorVersion < 4) || (serverMajorVersion == 4 && serverMinorVersion == 0 && opLower == QLatin1String("count"));
    if (opLower == QLatin1String("count") || (opLower == QLatin1String("countdocuments") && serverMajorVersion < 4)) {
        info.usesLegacyCount = (serverMajorVersion < 4) || legacyCountOnly;
        info.normalizedCommand = (serverMajorVersion < 4)
            ? QStringLiteral("count")
            : QStringLiteral("countDocuments");
    } else if (opLower == QLatin1String("createindexes") && serverMajorVersion == 3 && serverMinorVersion <= 4) {
        info.normalizedCommand = QStringLiteral("createIndex");
    } else if (opLower == QLatin1String("dropindexes") && serverMajorVersion == 3 && serverMinorVersion <= 4) {
        info.normalizedCommand = QStringLiteral("dropIndex");
    } else {
        info.normalizedCommand = info.operation;
    }
    return info;
}

QVector<QJsonObject> projectMongoDocumentFieldsForExport(const QVector<QJsonObject>& docs,
                                                         const QStringList& selectedFields) {
    if (selectedFields.isEmpty())
        return docs;
    QStringList wanted;
    for (const QString& f : selectedFields) {
        const QString cleaned = f.trimmed();
        if (!cleaned.isEmpty() && !wanted.contains(cleaned))
            wanted << cleaned;
    }
    if (wanted.isEmpty())
        return docs;
    QVector<QJsonObject> out;
    out.reserve(docs.size());
    for (const QJsonObject& src : docs) {
        QJsonObject projected;
        for (const QString& key : wanted) {
            if (src.contains(key))
                projected.insert(key, src.value(key));
        }
        out.append(projected);
    }
    return out;
}

MongoVersionCompatProfile mongoCompatibilityProfileForVersion(int majorVersion, int minorVersion) {
    MongoVersionCompatProfile profile;
    if (majorVersion <= 4) {
        profile.legacyWireMode = (majorVersion < 4 || minorVersion == 0);
        profile.supportsCountDocuments = (majorVersion > 4) || (majorVersion == 4 && minorVersion >= 0);
        if (majorVersion < 4) {
            profile.supportsCountDocuments = false;
            profile.supportsTransactions = false;
            profile.maxWireVersion = 6;
        } else if (majorVersion == 4 && minorVersion == 0) {
            profile.supportsTransactions = true;
            profile.maxWireVersion = 7;
        } else {
            profile.maxWireVersion = 9;
        }
    } else if (majorVersion == 5) {
        profile.maxWireVersion = 13;
    } else {
        profile.maxWireVersion = 21;
    }
    return profile;
}

namespace {
bool validateMongoCommandCollection(const QString& collection, QString* error) {
    const QString coll = collection.trimmed();
    if (coll.isEmpty() || coll.contains(QChar::Null)) {
        if (error)
            *error = quesail::trText(QStringLiteral("集合名称不能为空且不能包含空字符"));
        return false;
    }
    if (coll.toUtf8().size() > 255) {
        if (error)
            *error = quesail::trText(QStringLiteral("集合名称长度不能超过 255 字节"));
        return false;
    }
    return true;
}

bool parseMongoJsonObjectParam(const QString& rawJson,
                               const QString& fieldLabel,
                               bool allowEmpty,
                               QJsonObject& outObj,
                               QString* error) {
    const QString trimmed = rawJson.trimmed();
    if (trimmed.isEmpty()) {
        if (allowEmpty) {
            outObj = QJsonObject{};
            return true;
        }
        if (error)
            *error = quesail::trText(QStringLiteral("%1 不能为空")).arg(fieldLabel);
        return false;
    }
    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(trimmed.toUtf8(), &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        if (error) {
            const QString reason = err.error != QJsonParseError::NoError
                ? err.errorString()
                : quesail::trText(QStringLiteral("需要 JSON 对象"));
            *error = quesail::trText(QStringLiteral("%1 JSON 格式无效：%2")).arg(fieldLabel, reason);
        }
        return false;
    }
    outObj = doc.object();
    if (!validateMongoExtendedJsonTree(outObj, error))
        return false;
    return true;
}

QString autoMongoIndexName(const QJsonObject& keys) {
    QStringList parts;
    for (auto it = keys.constBegin(); it != keys.constEnd(); ++it) {
        QString valStr;
        if (it.value().isString())
            valStr = it.value().toString();
        else if (it.value().isDouble())
            valStr = QString::number(static_cast<qint64>(it.value().toDouble()));
        else
            valStr = QStringLiteral("1");
        parts << (it.key() + QLatin1Char('_') + valStr);
    }
    return parts.join(QLatin1Char('_'));
}

qint64 extractMongoExplainInt64(const QJsonValue& val) {
    if (val.isDouble())
        return static_cast<qint64>(val.toDouble());
    if (val.isString()) {
        bool ok = false;
        const qint64 n = val.toString().toLongLong(&ok);
        return ok ? n : -1;
    }
    if (val.isObject()) {
        const QJsonObject obj = val.toObject();
        if (obj.contains(QStringLiteral("$numberLong"))) {
            bool ok = false;
            const qint64 n = obj.value(QStringLiteral("$numberLong")).toString().toLongLong(&ok);
            return ok ? n : -1;
        }
        if (obj.contains(QStringLiteral("$numberInt"))) {
            bool ok = false;
            const qint64 n = obj.value(QStringLiteral("$numberInt")).toString().toLongLong(&ok);
            return ok ? n : -1;
        }
    }
    return -1;
}

void collectMongoExplainPlanStages(const QJsonObject& node,
                                   int depth,
                                   MongoExplainSummary& out) {
    if (depth > 64 || node.isEmpty())
        return;
    const QJsonObject queryPlan = node.value(QStringLiteral("queryPlan")).toObject();
    if (!queryPlan.isEmpty()) {
        collectMongoExplainPlanStages(queryPlan, depth + 1, out);
        return;
    }
    const QString stage = node.value(QStringLiteral("stage")).toString().trimmed();
    if (!stage.isEmpty()) {
        if (out.winningStage.isEmpty())
            out.winningStage = stage;
        if (!out.stages.contains(stage))
            out.stages.append(stage);
        if (stage == QLatin1String("COLLSCAN"))
            out.isCollectionScan = true;
    }
    const QString idxName = node.value(QStringLiteral("indexName")).toString().trimmed();
    if (!idxName.isEmpty() && out.indexName.isEmpty())
        out.indexName = idxName;

    static const QStringList childKeys{
        QStringLiteral("inputStage"), QStringLiteral("inputStages"),
        QStringLiteral("outerStage"), QStringLiteral("innerStage"),
        QStringLiteral("thenStage"), QStringLiteral("elseStage"),
        QStringLiteral("child"), QStringLiteral("children"),
        QStringLiteral("shards")
    };
    for (const QString& key : childKeys) {
        const QJsonValue child = node.value(key);
        if (child.isObject()) {
            collectMongoExplainPlanStages(child.toObject(), depth + 1, out);
        } else if (child.isArray()) {
            const QJsonArray arr = child.toArray();
            for (const QJsonValue& item : arr) {
                const QJsonObject obj = item.toObject();
                const QJsonValue wp = obj.value(QStringLiteral("winningPlan"));
                collectMongoExplainPlanStages(wp.isObject() ? wp.toObject() : obj, depth + 1, out);
            }
        }
    }
}

void extractMongoExplainStatsBlock(const QJsonObject& stats, MongoExplainSummary& out) {
    if (stats.isEmpty())
        return;
    if (out.nReturned < 0)
        out.nReturned = extractMongoExplainInt64(stats.value(QStringLiteral("nReturned")));
    if (out.docsExamined < 0)
        out.docsExamined = extractMongoExplainInt64(stats.value(QStringLiteral("totalDocsExamined")));
    if (out.keysExamined < 0)
        out.keysExamined = extractMongoExplainInt64(stats.value(QStringLiteral("totalKeysExamined")));
    if (out.executionTimeMillis < 0) {
        out.executionTimeMillis = extractMongoExplainInt64(stats.value(QStringLiteral("executionTimeMillis")));
        if (out.executionTimeMillis < 0)
            out.executionTimeMillis = extractMongoExplainInt64(stats.value(QStringLiteral("executionTimeMillisEstimate")));
    }
}
} // namespace

QJsonObject mongoFindCommand(const QString& collection,
                             const QString& filterJson,
                             const QString& projectionJson,
                             const QString& sortJson,
                             int limit,
                             int skip,
                             QString* error) {
    if (error) error->clear();
    if (!validateMongoCommandCollection(collection, error))
        return {};
    QJsonObject filterObj;
    if (!parseMongoJsonObjectParam(filterJson, quesail::trText(QStringLiteral("筛选条件 Filter")), true, filterObj, error))
        return {};
    QJsonObject projectionObj;
    if (!parseMongoJsonObjectParam(projectionJson, quesail::trText(QStringLiteral("投影 Projection")), true, projectionObj, error))
        return {};
    QJsonObject sortObj;
    if (!parseMongoJsonObjectParam(sortJson, quesail::trText(QStringLiteral("排序 Sort")), true, sortObj, error))
        return {};

    QJsonObject cmd;
    cmd.insert(QStringLiteral("find"), collection.trimmed());
    cmd.insert(QStringLiteral("filter"), filterObj);
    if (!projectionObj.isEmpty())
        cmd.insert(QStringLiteral("projection"), projectionObj);
    if (!sortObj.isEmpty())
        cmd.insert(QStringLiteral("sort"), sortObj);
    cmd.insert(QStringLiteral("limit"), qBound(1, limit, 1000));
    cmd.insert(QStringLiteral("skip"), qMax(0, skip));
    return cmd;
}

QJsonObject mongoAggregateCommand(const QString& collection,
                                  const QJsonArray& stagesArray,
                                  bool explain,
                                  int maxDocs,
                                  QString* error) {
    if (error) error->clear();
    if (!validateMongoCommandCollection(collection, error))
        return {};
    if (stagesArray.size() > 100) {
        if (error)
            *error = quesail::trText(QStringLiteral("聚合管道阶段数量不能超过 100"));
        return {};
    }
    for (int i = 0; i < stagesArray.size(); ++i) {
        const QJsonValue& stageVal = stagesArray.at(i);
        if (!stageVal.isObject() || stageVal.toObject().isEmpty()) {
            if (error)
                *error = quesail::trText(QStringLiteral("第 %1 个聚合阶段必须是非空 JSON 对象")).arg(i + 1);
            return {};
        }
        const QJsonObject stageObj = stageVal.toObject();
        bool hasOperator = false;
        for (auto it = stageObj.constBegin(); it != stageObj.constEnd(); ++it) {
            if (it.key().startsWith(QLatin1Char('$'))) {
                hasOperator = true;
                break;
            }
        }
        if (!hasOperator) {
            if (error)
                *error = quesail::trText(QStringLiteral("第 %1 个聚合阶段缺少以 $ 开头的管道操作符")).arg(i + 1);
            return {};
        }
        if (!validateMongoExtendedJsonTree(stageObj, error))
            return {};
    }

    QJsonObject aggCmd;
    aggCmd.insert(QStringLiteral("aggregate"), collection.trimmed());
    aggCmd.insert(QStringLiteral("pipeline"), stagesArray);
    if (explain) {
        aggCmd.insert(QStringLiteral("cursor"), QJsonObject{});
        QJsonObject explainCmd;
        explainCmd.insert(QStringLiteral("explain"), aggCmd);
        explainCmd.insert(QStringLiteral("verbosity"), QStringLiteral("executionStats"));
        return explainCmd;
    }
    const int boundedBatch = qBound(1, maxDocs, 5000);
    aggCmd.insert(QStringLiteral("cursor"), QJsonObject{{QStringLiteral("batchSize"), qMin(boundedBatch, 500)}});
    return aggCmd;
}

QJsonObject mongoCreateIndexCommand(const QString& collection,
                                    const QString& keysJson,
                                    const QString& name,
                                    bool unique,
                                    bool sparse,
                                    int ttlSeconds,
                                    const QString& partialFilterJson,
                                    QString* error) {
    if (error) error->clear();
    if (!validateMongoCommandCollection(collection, error))
        return {};
    QJsonObject keysObj;
    if (!parseMongoJsonObjectParam(keysJson, quesail::trText(QStringLiteral("索引键")), false, keysObj, error))
        return {};
    if (keysObj.isEmpty()) {
        if (error)
            *error = quesail::trText(QStringLiteral("索引键定义不能为空对象"));
        return {};
    }
    QJsonObject partialObj;
    if (!parseMongoJsonObjectParam(partialFilterJson, quesail::trText(QStringLiteral("部分过滤条件")), true, partialObj, error))
        return {};

    const QString resolvedName = name.trimmed().isEmpty() ? autoMongoIndexName(keysObj) : name.trimmed();
    if (resolvedName.contains(QChar::Null)) {
        if (error)
            *error = quesail::trText(QStringLiteral("索引名称不能包含空字符"));
        return {};
    }

    QJsonObject spec;
    spec.insert(QStringLiteral("key"), keysObj);
    spec.insert(QStringLiteral("name"), resolvedName);
    if (unique)
        spec.insert(QStringLiteral("unique"), true);
    if (sparse)
        spec.insert(QStringLiteral("sparse"), true);
    if (ttlSeconds >= 0)
        spec.insert(QStringLiteral("expireAfterSeconds"), ttlSeconds);
    if (!partialObj.isEmpty())
        spec.insert(QStringLiteral("partialFilterExpression"), partialObj);

    QJsonObject cmd;
    cmd.insert(QStringLiteral("createIndexes"), collection.trimmed());
    cmd.insert(QStringLiteral("indexes"), QJsonArray{spec});
    return cmd;
}

QJsonObject mongoDropIndexCommand(const QString& collection,
                                  const QString& indexName,
                                  QString* error) {
    if (error) error->clear();
    if (!validateMongoCommandCollection(collection, error))
        return {};
    const QString idx = indexName.trimmed();
    if (idx.isEmpty() || idx.contains(QChar::Null)) {
        if (error)
            *error = quesail::trText(QStringLiteral("索引名称不能为空"));
        return {};
    }
    if (idx == QLatin1String("_id_")) {
        if (error)
            *error = quesail::trText(QStringLiteral("不能删除主键索引 _id_"));
        return {};
    }
    if (idx == QLatin1String("*")) {
        if (error)
            *error = quesail::trText(QStringLiteral("不支持通配符删除全部索引"));
        return {};
    }
    QJsonObject cmd;
    cmd.insert(QStringLiteral("dropIndexes"), collection.trimmed());
    cmd.insert(QStringLiteral("index"), idx);
    return cmd;
}

QJsonObject mongoInsertDocumentCommand(const QString& collection,
                                       const QString& docJson,
                                       QString* error) {
    if (error) error->clear();
    if (!validateMongoCommandCollection(collection, error))
        return {};
    QJsonObject docObj;
    if (!parseMongoJsonObjectParam(docJson, quesail::trText(QStringLiteral("文档内容")), false, docObj, error))
        return {};
    QJsonObject cmd;
    cmd.insert(QStringLiteral("insert"), collection.trimmed());
    cmd.insert(QStringLiteral("documents"), QJsonArray{docObj});
    cmd.insert(QStringLiteral("ordered"), true);
    return cmd;
}

QJsonObject mongoReplaceDocumentCommand(const QString& collection,
                                        const QJsonValue& idValue,
                                        const QString& docJson,
                                        QString* error) {
    if (error) error->clear();
    if (!validateMongoCommandCollection(collection, error))
        return {};
    if (idValue.isUndefined() || idValue.isNull()) {
        if (error)
            *error = quesail::trText(QStringLiteral("缺少有效的 _id，无法替换文档"));
        return {};
    }
    QJsonObject docObj;
    if (!parseMongoJsonObjectParam(docJson, quesail::trText(QStringLiteral("文档内容")), false, docObj, error))
        return {};
    for (auto it = docObj.constBegin(); it != docObj.constEnd(); ++it) {
        if (it.key().startsWith(QLatin1Char('$'))) {
            if (error)
                *error = quesail::trText(QStringLiteral("替换文档的顶层字段不能以 $ 开头"));
            return {};
        }
    }
    if (docObj.contains(QStringLiteral("_id")) && docObj.value(QStringLiteral("_id")) != idValue) {
        if (error)
            *error = quesail::trText(QStringLiteral("替换文档不能修改主键值 _id"));
        return {};
    }
    docObj.insert(QStringLiteral("_id"), idValue);

    QJsonObject updateEntry;
    updateEntry.insert(QStringLiteral("q"), QJsonObject{{QStringLiteral("_id"), idValue}});
    updateEntry.insert(QStringLiteral("u"), docObj);
    updateEntry.insert(QStringLiteral("multi"), false);
    updateEntry.insert(QStringLiteral("upsert"), false);

    QJsonObject cmd;
    cmd.insert(QStringLiteral("update"), collection.trimmed());
    cmd.insert(QStringLiteral("updates"), QJsonArray{updateEntry});
    cmd.insert(QStringLiteral("ordered"), true);
    return cmd;
}

QJsonObject mongoDeleteDocumentCommand(const QString& collection,
                                       const QJsonValue& idValue,
                                       QString* error) {
    if (error) error->clear();
    if (!validateMongoCommandCollection(collection, error))
        return {};
    if (idValue.isUndefined() || idValue.isNull()) {
        if (error)
            *error = quesail::trText(QStringLiteral("缺少有效的 _id，无法删除文档"));
        return {};
    }
    QJsonObject delEntry;
    delEntry.insert(QStringLiteral("q"), QJsonObject{{QStringLiteral("_id"), idValue}});
    delEntry.insert(QStringLiteral("limit"), 1);

    QJsonObject cmd;
    cmd.insert(QStringLiteral("delete"), collection.trimmed());
    cmd.insert(QStringLiteral("deletes"), QJsonArray{delEntry});
    cmd.insert(QStringLiteral("ordered"), true);
    return cmd;
}

QJsonObject mongoExplainCommand(const QString& innerCommandJson,
                                const QString& verbosity,
                                QString* error) {
    if (error) error->clear();
    QJsonObject innerObj;
    if (!parseMongoJsonObjectParam(innerCommandJson, quesail::trText(QStringLiteral("待解释命令")), false, innerObj, error))
        return {};
    if (innerObj.isEmpty()) {
        if (error)
            *error = quesail::trText(QStringLiteral("待解释的 MongoDB 命令不能为空"));
        return {};
    }
    if (innerObj.contains(QStringLiteral("$db")) || innerObj.contains(QStringLiteral("lsid"))) {
        if (error)
            *error = quesail::trText(QStringLiteral("待解释命令不能包含 $db 或 lsid 字段"));
        return {};
    }
    QString verb = verbosity.trimmed();
    if (verb.isEmpty())
        verb = QStringLiteral("executionStats");
    if (verb != QLatin1String("queryPlanner") &&
        verb != QLatin1String("executionStats") &&
        verb != QLatin1String("allPlansExecution")) {
        if (error)
            *error = quesail::trText(QStringLiteral("不支持的 explain 详细级别：%1")).arg(verb);
        return {};
    }
    QJsonObject cmd;
    cmd.insert(QStringLiteral("explain"), innerObj);
    cmd.insert(QStringLiteral("verbosity"), verb);
    return cmd;
}

QString serializeMongoCommandJson(const QJsonObject& command, bool indented) {
    if (command.isEmpty())
        return QStringLiteral("{}");
    static constexpr const char* kCommandKeys[] = {
        "explain",
        "insert",
        "update",
        "delete",
        "find",
        "aggregate",
        "count",
        "distinct",
        "listDatabases",
        "listCollections",
        "listIndexes",
        "create",
        "drop",
        "dropDatabase",
        "createIndexes",
        "dropIndexes",
        "collMod",
        "renameCollection",
        "dbStats",
        "collStats",
        "ping",
        "buildInfo",
        "serverStatus",
        "replSetGetStatus",
        "currentOp",
        "killOp",
        "validate",
        "usersInfo",
        "rolesInfo",
        "createUser",
        "updateUser",
        "dropUser",
        "createRole",
        "dropRole",
        "grantRolesToUser",
        "revokeRolesFromUser",
        "grantRolesToRole",
        "revokeRolesFromRole",
        "grantPrivilegesToRole",
        "revokePrivilegesFromRole",
    };
    QString primaryKey;
    for (const char* candidate : kCommandKeys) {
        const QString key = QString::fromLatin1(candidate);
        if (command.contains(key)) {
            primaryKey = key;
            break;
        }
    }
    if (primaryKey.isEmpty()) {
        return QString::fromUtf8(
            QJsonDocument(command).toJson(indented ? QJsonDocument::Indented : QJsonDocument::Compact));
    }

    QStringList orderedKeys;
    orderedKeys.reserve(command.size());
    orderedKeys.append(primaryKey);
    for (auto it = command.constBegin(); it != command.constEnd(); ++it) {
        if (it.key() != primaryKey)
            orderedKeys.append(it.key());
    }

    const auto encodeFieldValue = [indented](const QString& key, const QJsonValue& value) -> QString {
        if (key == QLatin1String("explain") && value.isObject())
            return serializeMongoCommandJson(value.toObject(), indented);
        if (indented) {
            if (value.isObject())
                return QString::fromUtf8(QJsonDocument(value.toObject()).toJson(QJsonDocument::Indented)).trimmed();
            if (value.isArray())
                return QString::fromUtf8(QJsonDocument(value.toArray()).toJson(QJsonDocument::Indented)).trimmed();
        }
        return jsonValue(value);
    };

    if (!indented) {
        QString out = QStringLiteral("{");
        for (int i = 0; i < orderedKeys.size(); ++i) {
            if (i > 0)
                out += QLatin1Char(',');
            const QString& key = orderedKeys.at(i);
            out += jsonValue(key) + QLatin1Char(':') + encodeFieldValue(key, command.value(key));
        }
        out += QLatin1Char('}');
        return out;
    }

    QString out = QStringLiteral("{\n");
    for (int i = 0; i < orderedKeys.size(); ++i) {
        if (i > 0)
            out += QStringLiteral(",\n");
        const QString& key = orderedKeys.at(i);
        QString valText = encodeFieldValue(key, command.value(key));
        valText.replace(QLatin1String("\n"), QLatin1String("\n    "));
        out += QStringLiteral("    ") + jsonValue(key) + QStringLiteral(": ") + valText;
    }
    out += QStringLiteral("\n}");
    return out;
}

MongoExplainSummary summarizeMongoExplainReply(const QString& replyJson) {
    MongoExplainSummary summary;
    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(replyJson.toUtf8(), &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        summary.error = quesail::trText(QStringLiteral("执行计划 JSON 格式无效"));
        return summary;
    }
    const QJsonObject root = doc.object();
    bool foundPlanOrStats = false;

    const QJsonObject queryPlanner = root.value(QStringLiteral("queryPlanner")).toObject();
    if (!queryPlanner.isEmpty()) {
        foundPlanOrStats = true;
        collectMongoExplainPlanStages(queryPlanner.value(QStringLiteral("winningPlan")).toObject(), 0, summary);
    }
    const QJsonObject execStats = root.value(QStringLiteral("executionStats")).toObject();
    if (!execStats.isEmpty()) {
        foundPlanOrStats = true;
        extractMongoExplainStatsBlock(execStats, summary);
    }

    const QJsonArray stages = root.value(QStringLiteral("stages")).toArray();
    for (const QJsonValue& stageVal : stages) {
        const QJsonObject stageObj = stageVal.toObject();
        if (stageObj.isEmpty())
            continue;
        foundPlanOrStats = true;
        const QJsonObject cursorStage = stageObj.value(QStringLiteral("$cursor")).toObject();
        if (!cursorStage.isEmpty()) {
            const QJsonObject cp = cursorStage.value(QStringLiteral("queryPlanner")).toObject();
            if (!cp.isEmpty())
                collectMongoExplainPlanStages(cp.value(QStringLiteral("winningPlan")).toObject(), 0, summary);
            extractMongoExplainStatsBlock(cursorStage.value(QStringLiteral("executionStats")).toObject(), summary);
        }
        for (auto it = stageObj.constBegin(); it != stageObj.constEnd(); ++it) {
            if (it.key().startsWith(QLatin1Char('$')) && it.key() != QLatin1String("$cursor")) {
                if (!summary.stages.contains(it.key()))
                    summary.stages.append(it.key());
                if (summary.winningStage.isEmpty())
                    summary.winningStage = it.key();
            }
        }
    }

    const QJsonObject shards = root.value(QStringLiteral("shards")).toObject();
    if (!shards.isEmpty()) {
        foundPlanOrStats = true;
        for (auto it = shards.constBegin(); it != shards.constEnd(); ++it) {
            const QJsonObject shardObj = it.value().toObject();
            const QJsonObject sp = shardObj.value(QStringLiteral("queryPlanner")).toObject();
            if (!sp.isEmpty())
                collectMongoExplainPlanStages(sp.value(QStringLiteral("winningPlan")).toObject(), 0, summary);
            extractMongoExplainStatsBlock(shardObj.value(QStringLiteral("executionStats")).toObject(), summary);
        }
    }

    if (!foundPlanOrStats) {
        summary.error = quesail::trText(QStringLiteral("响应中未包含 queryPlanner、executionStats 或 stages 信息"));
        return summary;
    }

    summary.valid = true;
    return summary;
}
}
