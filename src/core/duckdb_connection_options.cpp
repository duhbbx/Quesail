// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "duckdb_connection_options.hpp"

#include "quesail/i18n.hpp"
#include "quesail/local_file_analytics.hpp"
#include <QFileInfo>
#include <QJsonArray>
#include <QRegularExpression>
#include <QSet>

namespace quesail {
namespace {

constexpr int kMaxDuckDbExtensions = 16;
constexpr int kMaxDuckDbAttached = 16;

QString quoteDuckDbIdent(QString ident) {
    return QLatin1Char('"') + ident.replace(QLatin1Char('"'), QStringLiteral("\"\"")) + QLatin1Char('"');
}

QString quoteDuckDbLiteral(QString value) {
    return QLatin1Char('\'') + value.replace(QLatin1Char('\''), QStringLiteral("''")) + QLatin1Char('\'');
}

bool isValidExtensionName(const QString &name) {
    static const QRegularExpression re(QStringLiteral("^[A-Za-z][A-Za-z0-9_]{0,63}$"));
    return re.match(name).hasMatch();
}

bool isValidAttachAlias(const QString &alias) {
    static const QRegularExpression re(QStringLiteral("^[A-Za-z_][A-Za-z0-9_]{0,63}$"));
    return re.match(alias).hasMatch();
}

bool isValidMemoryLimit(const QString &limit) {
    static const QRegularExpression re(
        QStringLiteral("^\\d+(?:\\.\\d+)?\\s*(?:B|KB|KiB|MB|MiB|GB|GiB|TB|TiB)$"),
        QRegularExpression::CaseInsensitiveOption);
    return re.match(limit).hasMatch();
}

bool hasControlChars(const QString &value) {
    return value.contains(QChar(0)) || value.contains(QLatin1Char('\r')) ||
           value.contains(QLatin1Char('\n'));
}

bool isMotherDuckProfile(const ConnectionProfile &profile) {
    const QString db = profile.database.trimmed();
    return profile.duckdb.motherDuck || isMotherDuckConnectionTarget(db) ||
           db.startsWith(QLatin1String("motherduck:"), Qt::CaseInsensitive);
}

} // namespace

QJsonObject duckDbConnectionOptionsToJson(const DuckDbConnectionOptions &opt) {
    QJsonArray attached;
    for (int i = 0; i < int(opt.attachedDatabases.size()); ++i) {
        const auto &pair = opt.attachedDatabases.at(i);
        attached.append(QJsonObject{
            {QStringLiteral("alias"), pair.first},
            {QStringLiteral("path"), pair.second},
        });
    }
    return QJsonObject{
        {QStringLiteral("inMemory"), opt.inMemory},
        {QStringLiteral("motherDuck"), opt.motherDuck},
        {QStringLiteral("encrypted"), opt.encrypted},
        {QStringLiteral("memoryLimit"), opt.memoryLimit},
        {QStringLiteral("threads"), opt.threads},
        {QStringLiteral("tempDirectory"), opt.tempDirectory},
        {QStringLiteral("preserveInsertionOrder"), opt.preserveInsertionOrder},
        {QStringLiteral("autoLoadExtensions"), opt.autoLoadExtensions},
        {QStringLiteral("autoInstallExtensions"), opt.autoInstallExtensions},
        {QStringLiteral("allowUnsignedExtensions"), opt.allowUnsignedExtensions},
        {QStringLiteral("preloadExtensions"), QJsonArray::fromStringList(opt.preloadExtensions)},
        {QStringLiteral("attachedDatabases"), attached},
    };
}

void readDuckDbConnectionOptions(DuckDbConnectionOptions &opt, const QJsonObject &obj) {
    opt = {};
    opt.inMemory = obj.value(QStringLiteral("inMemory")).toBool(false);
    opt.motherDuck = obj.value(QStringLiteral("motherDuck")).toBool(false);
    opt.encrypted = obj.value(QStringLiteral("encrypted")).toBool(false);
    opt.memoryLimit = obj.value(QStringLiteral("memoryLimit")).toString().trimmed();
    opt.threads = qBound(0, obj.value(QStringLiteral("threads")).toInt(0), 256);
    opt.tempDirectory = obj.value(QStringLiteral("tempDirectory")).toString().trimmed();
    opt.preserveInsertionOrder = obj.value(QStringLiteral("preserveInsertionOrder")).toBool(true);
    opt.autoLoadExtensions = obj.value(QStringLiteral("autoLoadExtensions")).toBool(true);
    opt.autoInstallExtensions = obj.value(QStringLiteral("autoInstallExtensions")).toBool(false);
    opt.allowUnsignedExtensions = obj.value(QStringLiteral("allowUnsignedExtensions")).toBool(false);

    const QJsonArray exts = obj.value(QStringLiteral("preloadExtensions")).toArray();
    for (int i = 0; i < int(exts.size()) && int(opt.preloadExtensions.size()) < kMaxDuckDbExtensions; ++i) {
        const QString name = exts.at(i).toString().trimmed();
        if (!name.isEmpty())
            opt.preloadExtensions.push_back(name);
    }

    const QJsonArray attached = obj.value(QStringLiteral("attachedDatabases")).toArray();
    for (int i = 0; i < int(attached.size()) && int(opt.attachedDatabases.size()) < kMaxDuckDbAttached; ++i) {
        const QJsonObject item = attached.at(i).toObject();
        const QString alias = item.value(QStringLiteral("alias")).toString().trimmed();
        const QString path = item.value(QStringLiteral("path")).toString().trimmed();
        if (!alias.isEmpty() && !path.isEmpty())
            opt.attachedDatabases.push_back(qMakePair(alias, path));
    }
}

QString effectiveDuckDbTarget(const ConnectionProfile &profile) {
    const QString db = profile.database.trimmed();
    if (profile.duckdb.inMemory || db == QLatin1String(":memory:"))
        return QStringLiteral(":memory:");
    if (isMotherDuckProfile(profile)) {
        if (db.isEmpty())
            return QStringLiteral("md:");
        if (db.startsWith(QLatin1String("md:"), Qt::CaseInsensitive))
            return QStringLiteral("md:") + db.mid(3);
        if (db.startsWith(QLatin1String("motherduck:"), Qt::CaseInsensitive))
            return QStringLiteral("md:") + db.mid(11);
        return QStringLiteral("md:") + db;
    }
    return profile.database;
}

QString buildDuckDbEncryptedAttachSql(const QString &absPath, const QString &key, bool readOnly) {
    const QString path = absPath.trimmed();
    if (path.isEmpty() || key.isEmpty() || hasControlChars(path) || hasControlChars(key))
        return {};
    QString opts = QStringLiteral("ENCRYPTION_KEY %1").arg(quoteDuckDbLiteral(key));
    if (readOnly)
        opts += QStringLiteral(", READ_ONLY");
    return QStringLiteral("ATTACH %1 AS \"main_enc\" (%2); USE \"main_enc\";")
        .arg(quoteDuckDbLiteral(path), opts);
}

QString validateDuckDbConnectionOptions(const ConnectionProfile &profile) {
    const auto &opt = profile.duckdb;
    const QString db = profile.database.trimmed();
    const bool isMd = isMotherDuckProfile(profile);
    const bool isMem = opt.inMemory || db == QLatin1String(":memory:");
    if (isMem && isMd)
        return quesail::trText(QStringLiteral("内存数据库不能同时启用 MotherDuck 云端模式"));
    if (opt.encrypted && isMd)
        return quesail::trText(QStringLiteral("MotherDuck 云端连接不支持本地文件加密"));
    if (opt.encrypted && isMem)
        return quesail::trText(QStringLiteral("内存数据库不支持文件加密"));
    if (isMd) {
        if (hasControlChars(effectiveDuckDbTarget(profile)))
            return quesail::trText(QStringLiteral("MotherDuck 数据库名称包含无效字符"));
    } else if (!isMem && !QFileInfo(profile.database).isFile()) {
        return quesail::trText(QStringLiteral("请选择已存在的 DuckDB 文件"));
    }
    if (profile.ssh.enabled || profile.tls)
        return quesail::trText(QStringLiteral("DuckDB 本地文件不使用 SSH 或 TLS"));
    if (!opt.memoryLimit.trimmed().isEmpty() && !isValidMemoryLimit(opt.memoryLimit.trimmed()))
        return quesail::trText(QStringLiteral("DuckDB 内存上限格式无效，例如 4GB、512MiB"));
    if (opt.threads < 0 || opt.threads > 256)
        return quesail::trText(QStringLiteral("DuckDB 线程数须在 0（自动）至 256 之间"));
    if (opt.tempDirectory.contains(QChar(0)) || opt.tempDirectory.contains(QLatin1Char('\r')) ||
        opt.tempDirectory.contains(QLatin1Char('\n')))
        return quesail::trText(QStringLiteral("DuckDB 临时目录路径包含无效字符"));
    if (int(opt.preloadExtensions.size()) > kMaxDuckDbExtensions)
        return quesail::trText(QStringLiteral("DuckDB 预加载扩展最多支持 %1 个")).arg(kMaxDuckDbExtensions);
    for (int i = 0; i < int(opt.preloadExtensions.size()); ++i) {
        const QString ext = opt.preloadExtensions.at(i).trimmed();
        if (!isValidExtensionName(ext))
            return quesail::trText(QStringLiteral("DuckDB 扩展名称无效：%1")).arg(ext);
    }
    if (int(opt.attachedDatabases.size()) > kMaxDuckDbAttached)
        return quesail::trText(QStringLiteral("DuckDB 附加数据库最多支持 %1 个")).arg(kMaxDuckDbAttached);
    QSet<QString> seenAliases;
    for (int i = 0; i < int(opt.attachedDatabases.size()); ++i) {
        const QString alias = opt.attachedDatabases.at(i).first.trimmed();
        const QString path = opt.attachedDatabases.at(i).second.trimmed();
        if (!isValidAttachAlias(alias))
            return quesail::trText(QStringLiteral("DuckDB 附加数据库别名无效：%1")).arg(alias);
        const QString lower = alias.toLower();
        if (lower == QLatin1String("main") || lower == QLatin1String("temp") || lower == QLatin1String("system"))
            return quesail::trText(QStringLiteral("DuckDB 附加数据库不能使用保留别名：%1")).arg(alias);
        if (seenAliases.contains(lower))
            return quesail::trText(QStringLiteral("DuckDB 附加数据库别名重复：%1")).arg(alias);
        seenAliases.insert(lower);
        if (path.isEmpty() || path.contains(QChar(0)) || path.contains(QLatin1Char('\r')) ||
            path.contains(QLatin1Char('\n')))
            return quesail::trText(QStringLiteral("DuckDB 附加数据库路径无效：%1")).arg(alias);
    }
    return {};
}

QStringList buildDuckDbSessionBootstrapSql(const ConnectionProfile &profile) {
    QStringList sqls;
    const auto &opt = profile.duckdb;
    for (int i = 0; i < int(opt.preloadExtensions.size()); ++i) {
        const QString ext = opt.preloadExtensions.at(i).trimmed();
        if (!isValidExtensionName(ext))
            continue;
        if (opt.autoInstallExtensions)
            sqls << QStringLiteral("INSTALL %1;").arg(ext);
        sqls << QStringLiteral("LOAD %1;").arg(ext);
    }
    for (int i = 0; i < int(opt.attachedDatabases.size()); ++i) {
        const QString alias = opt.attachedDatabases.at(i).first.trimmed();
        QString path = opt.attachedDatabases.at(i).second.trimmed();
        if (!isValidAttachAlias(alias) || path.isEmpty())
            continue;
        const QString lower = alias.toLower();
        if (lower == QLatin1String("main") || lower == QLatin1String("temp") || lower == QLatin1String("system"))
            continue;
        bool attachReadOnly = profile.readOnly;
        if (path.endsWith(QLatin1String(":ro"), Qt::CaseInsensitive)) {
            attachReadOnly = true;
            path.chop(3);
            path = path.trimmed();
        }
        if (path.isEmpty() || path.contains(QChar(0)) || path.contains(QLatin1Char('\r')) ||
            path.contains(QLatin1Char('\n')))
            continue;
        QString stmt = QStringLiteral("ATTACH %1 AS %2").arg(quoteDuckDbLiteral(path), quoteDuckDbIdent(alias));
        if (attachReadOnly)
            stmt += QStringLiteral(" (READ_ONLY)");
        stmt += QLatin1Char(';');
        sqls << stmt;
    }
    return sqls;
}

} // namespace quesail
