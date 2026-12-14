#include "quesail/remote_sqlite.hpp"
#include "quesail/i18n.hpp"
#include "collector.hpp"

#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <QUrl>
#include <QUrlQuery>

namespace quesail {
using native::fail;

bool isSqliteHttpInfoCommand(const QString& text) {
    if (!text.trimmed().startsWith('{')) return false;
    const auto object = QJsonDocument::fromJson(text.toUtf8()).object();
    return object.size() == 1 && object.value("operation").toString() == "info";
}

bool validateSqliteHttpStatement(const QString& sqlText, qsizetype parameterCount, bool readOnly, bool definition) {
    const auto sql = sqlText.toUtf8();
    if (sql.isEmpty() || sql.size() > 1024*1024 || parameterCount > 999)
        fail("HTTP SQLite 请求超出了单条语句或参数上限。");
    native::validate(sqlText, sql::Dialect::SQLite, definition);
    const auto scanned = sql::lex(sql.toStdString(), sql::Dialect::SQLite);
    QByteArray statement;
    int depth = 0;
    QList<QByteArray> tokens;
    for (const auto& token : scanned.tokens) {
        if (token.kind == sql::TokenKind::Comment) continue;
        const auto word = sql.mid(token.begin, token.end-token.begin).toUpper();
        tokens << word;
        if (word == "(") ++depth;
        if (word == ")") --depth;
        if (depth != 0 || token.kind != sql::TokenKind::Word) continue;
        if (statement.isEmpty()) {
            statement = word;
            if (statement != "WITH" && statement != "PRAGMA") break;
        } else if (word == "SELECT" || word == "INSERT" || word == "UPDATE" ||
                   word == "DELETE" || word == "REPLACE" || word == "VALUES") {
            statement = word;
            break;
        }
    }
    static const QSet<QByteArray> unsupported{"BEGIN","END","SAVEPOINT","RELEASE","COMMIT","ROLLBACK",
        "ATTACH","DETACH","VACUUM"};
    if (unsupported.contains(statement))
        fail("当前 HTTP SQLite 连接以单个请求完成操作，不支持该会话语句。");
    if (statement == "PRAGMA") {
        const auto nameIndex = tokens.value(2)=="." ? 3 : 1;
        const auto name = tokens.value(nameIndex);
        const auto arguments = tokens.value(nameIndex+1);
        static const QSet<QByteArray> readers{"TABLE_INFO","TABLE_XINFO","TABLE_LIST","INDEX_INFO","INDEX_XINFO",
            "INDEX_LIST","FOREIGN_KEY_LIST","FOREIGN_KEY_CHECK","INTEGRITY_CHECK","QUICK_CHECK"};
        static const QSet<QByteArray> settings{"SCHEMA_VERSION","USER_VERSION","COMPILE_OPTIONS","FUNCTION_LIST",
            "DATABASE_LIST","COLLATION_LIST"};
        if (arguments=="=" || (!readers.contains(name) &&
            !(settings.contains(name) && (arguments.isEmpty() || arguments==";"))))
            fail("当前 HTTP SQLite 连接仅支持读取已知的 PRAGMA 目录信息。");
    }
    const bool read = statement == "SELECT" || statement == "VALUES" || statement == "EXPLAIN" || statement == "PRAGMA";
    if (readOnly && !read) fail("只读连接只允许查询。");
    return read;
}

QString buildLibSqlUserTablesCatalogSql() {
    return QStringLiteral(
        "SELECT name, sql FROM sqlite_master "
        "WHERE type = 'table' "
        "AND name NOT LIKE 'sqlite_%' "
        "AND name NOT LIKE '_litestream_%' "
        "AND name NOT LIKE 'libsql_%' "
        "ORDER BY name;");
}

SqliteEncryptionCipherFamily classifySqliteEncryptionCipherFamily(const QString& cipherHint) {
    const QString h = cipherHint.trimmed().toLower();
    if (h.isEmpty() || h == QLatin1String("none"))
        return SqliteEncryptionCipherFamily::None;
    if (h.contains(QLatin1String("rc4")) || h.contains(QLatin1String("system.data.sqlite")))
        return SqliteEncryptionCipherFamily::LegacyRc4;
    if (h.contains(QLatin1String("sqlcipher3")) || h.contains(QLatin1String("v3")))
        return SqliteEncryptionCipherFamily::SqlCipherV3;
    if (h.contains(QLatin1String("sqlcipher")))
        return SqliteEncryptionCipherFamily::SqlCipherV4;
    if (h.contains(QLatin1String("see")) || h.contains(QLatin1String("aes")))
        return SqliteEncryptionCipherFamily::SeeAes;
    return SqliteEncryptionCipherFamily::None;
}

QStringList resolveCloudflareD1ColumnOrder(const QJsonObject& firstRowObject,
                                          const QStringList& declaredColumns) {
    QStringList ordered;
    QSet<QString> seen;
    for (const QString& raw : declaredColumns) {
        const QString col = raw.trimmed();
        if (!col.isEmpty() && !seen.contains(col)) {
            seen.insert(col);
            ordered << col;
        }
    }
    const QStringList keys = firstRowObject.keys();
    for (const QString& key : keys) {
        if (!key.isEmpty() && !seen.contains(key)) {
            seen.insert(key);
            ordered << key;
        }
    }
    return ordered;
}

qint64 decodeLibSqlIntegerValue(const QJsonValue& jsonVal, bool* ok) {
    if (jsonVal.isDouble()) {
        if (ok) *ok = true;
        return static_cast<qint64>(jsonVal.toDouble());
    }
    if (jsonVal.isString()) {
        bool parsed = false;
        const qint64 v = jsonVal.toString().trimmed().toLongLong(&parsed);
        if (ok) *ok = parsed;
        return parsed ? v : 0;
    }
    if (ok) *ok = false;
    return 0;
}

ParsedLibSqlFileUri parseLibSqlFileUri(const QString& uri) {
    ParsedLibSqlFileUri out;
    const QString raw = uri.trimmed();
    if (!raw.startsWith(QLatin1String("file:"), Qt::CaseInsensitive)) {
        out.error = QStringLiteral("libSQL 本地 URI 必须以 file: 开头。");
        return out;
    }
    const QUrl url(raw, QUrl::TolerantMode);
    QString path = url.toLocalFile();
    if (path.isEmpty()) {
        const int qIdx = raw.indexOf(QLatin1Char('?'));
        path = raw.mid(5, (qIdx >= 0) ? (qIdx - 5) : -1);
    }
    out.filePath = QDir::cleanPath(path.trimmed());
    if (out.filePath.isEmpty()) {
        out.error = QStringLiteral("libSQL file: URI 缺少文件路径。");
        return out;
    }
    const QUrlQuery q(url);
    for (const auto& kv : q.queryItems(QUrl::FullyDecoded))
        out.queryParams.insert(kv.first, kv.second);
    out.valid = true;
    return out;
}

SqlitePathValidation validateSqliteDatabasePath(const QString& rawPath, bool createIfMissing) {
    SqlitePathValidation res;
    const QString trimmed = rawPath.trimmed();
    if (trimmed.isEmpty() || trimmed.contains(QChar::Null)) {
        res.error = QStringLiteral("SQLite 文件路径不能为空。");
        return res;
    }
    if (trimmed == QLatin1String(":memory:")) {
        res.valid = true;
        res.normalizedPath = trimmed;
        res.createEmptyAllowed = true;
        return res;
    }
    const QFileInfo fi(trimmed);
    res.normalizedPath = QDir::cleanPath(fi.filePath());
    res.exists = fi.exists();
    if (fi.isDir()) {
        res.error = QStringLiteral("SQLite 路径指向目录而非数据库文件。");
        return res;
    }
    if (!res.exists && !createIfMissing) {
        res.error = quesail::trText(QStringLiteral("SQLite 数据库文件不存在：%1")).arg(res.normalizedPath);
        return res;
    }
    res.createEmptyAllowed = createIfMissing;
    res.valid = true;
    return res;
}

bool didSqliteFileGetRecreated(qint64 prevSize,
                               qint64 prevMtimeMs,
                               qint64 currSize,
                               qint64 currMtimeMs,
                               bool existedBefore,
                               bool existsNow) {
    if (!existedBefore && existsNow)
        return true;
    if (existedBefore && !existsNow)
        return false;
    return (currMtimeMs != prevMtimeMs) || (currSize < prevSize);
}

QStringList buildSqliteCipherInitPragmas(const QString& cipherProfile, int kdfIter, int pageSize) {
    QStringList pragmas;
    const QString lower = cipherProfile.trimmed().toLower();
    if (lower.contains(QLatin1String("v3")) || lower.contains(QLatin1String("3")))
        pragmas << QStringLiteral("PRAGMA cipher_compatibility = 3;");
    else if (lower.contains(QLatin1String("v4")) || lower.contains(QLatin1String("4")))
        pragmas << QStringLiteral("PRAGMA cipher_compatibility = 4;");
    if (kdfIter > 0)
        pragmas << QStringLiteral("PRAGMA kdf_iter = %1;").arg(qBound(1000, kdfIter, 2000000));
    if (pageSize > 0)
        pragmas << QStringLiteral("PRAGMA cipher_page_size = %1;").arg(qBound(512, pageSize, 65536));
    return pragmas;
}
}
