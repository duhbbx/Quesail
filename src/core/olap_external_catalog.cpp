// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/olap_external_catalog.hpp"

#include "quesail/catalog.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/i18n.hpp"

#include <QSet>
#include <cstddef>
#include <cstdint>
#include <stdexcept>

namespace quesail {
namespace {

bool hasControlChars(const QString &value, bool allowNewline) {
    for (int i = 0; i < value.size(); ++i) {
        const ushort code = value.at(i).unicode();
        if (code == 0)
            return true;
        if (code < 0x20 || code == 0x7F) {
            if (allowNewline && (code == '\n' || code == '\r' || code == '\t'))
                continue;
            return true;
        }
    }
    return false;
}

bool validOlapIdent(const QString &name) {
    const QString trimmed = name.trimmed();
    return !trimmed.isEmpty() && trimmed.size() <= 512 && !hasControlChars(trimmed, false);
}

QString quoteOlapIdentStrict(const QString &name, DatabaseKind kind, const QString &label) {
    const QString trimmed = name.trimmed();
    if (!validOlapIdent(trimmed))
        throw std::runtime_error(quesail::trText(QStringLiteral("%1无效或包含非法字符。")).arg(label).toStdString());
    return quoteIdentifier(trimmed, kind);
}

QString escapeDoubleQuotedProperty(QString value) {
    value.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
    value.replace(QLatin1Char('"'), QStringLiteral("\\\""));
    return QLatin1Char('"') + value + QLatin1Char('"');
}

QString escapeSingleQuotedLiteral(QString value) {
    value.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
    value.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QLatin1Char('\'') + value + QLatin1Char('\'');
}

bool isProtectedOlapSystemDatabase(const QString &database) {
    static const QSet<QString> kSystem{
        QStringLiteral("information_schema"),
        QStringLiteral("__internal_schema"),
        QStringLiteral("_statistics_"),
        QStringLiteral("mysql"),
        QStringLiteral("sys"),
    };
    return kSystem.contains(database.trimmed().toLower());
}

} // namespace

QString olapDefaultInternalCatalogName(DatabaseKind kind) {
    return kind == DatabaseKind::StarRocks ? QStringLiteral("default_catalog")
                                           : QStringLiteral("internal");
}

bool isOlapInternalCatalogName(const QString &name) {
    const QString trimmed = name.trimmed();
    return trimmed.isEmpty() ||
           trimmed.compare(QLatin1String("internal"), Qt::CaseInsensitive) == 0 ||
           trimmed.compare(QLatin1String("default_catalog"), Qt::CaseInsensitive) == 0;
}

bool isOlapExternalCatalogNodeKind(const QString &kind) {
    return kind == QLatin1String("externalCatalog") ||
           kind == QLatin1String("externalCatalogDb") ||
           kind == QLatin1String("externalCatalogTable");
}

OlapCatalogDatabaseRef parseOlapCatalogDatabase(const QString &encoded) {
    OlapCatalogDatabaseRef out;
    const QString trimmed = encoded.trimmed();
    if (trimmed.isEmpty())
        return out;
    const int dot = trimmed.indexOf(QLatin1Char('.'));
    if (dot < 0) {
        out.database = trimmed;
        return out;
    }
    const QString cat = trimmed.left(dot).trimmed();
    const QString db = trimmed.mid(dot + 1).trimmed();
    out.catalog = isOlapInternalCatalogName(cat) ? QString{} : cat;
    out.database = db;
    return out;
}

QString encodeOlapCatalogDatabase(const QString &catalog, const QString &database) {
    const QString cat = catalog.trimmed();
    const QString db = database.trimmed();
    if (isOlapInternalCatalogName(cat))
        return db;
    return cat + QLatin1Char('.') + db;
}

QString olapCatalogName(const CatalogNode &node, const ConnectionProfile &profile) {
    QString propCat = node.tableProperties.value(QStringLiteral("catalogName")).toString().trimmed();
    if (!propCat.isEmpty())
        return isOlapInternalCatalogName(propCat) ? QString{} : propCat;
    if (isOlapExternalCatalogNodeKind(node.kind)) {
        const QString fallback = (node.kind == QLatin1String("externalCatalog") && !node.object.trimmed().isEmpty())
                                     ? node.object.trimmed()
                                     : node.key.trimmed();
        if (!fallback.isEmpty())
            return isOlapInternalCatalogName(fallback) ? QString{} : fallback;
    }
    if (node.kind == QLatin1String("database"))
        return {};
    return parseOlapCatalogDatabase(profile.database).catalog;
}

QString olapQualifiedDatabaseName(const QString &catalog,
                                  const QString &database,
                                  DatabaseKind kind) {
    const QString cat = catalog.trimmed();
    const QString db = database.trimmed();
    if (db.isEmpty())
        return {};
    const QString qDb = quoteIdentifier(db, kind);
    if (isOlapInternalCatalogName(cat))
        return qDb;
    return quoteIdentifier(cat, kind) + QLatin1Char('.') + qDb;
}

QString olapQualifiedTableName(const QString &catalog,
                               const QString &database,
                               const QString &table,
                               DatabaseKind kind) {
    const QString tbl = table.trimmed();
    if (tbl.isEmpty())
        return {};
    const QString qTbl = quoteIdentifier(tbl, kind);
    const QString db = database.trimmed();
    if (db.isEmpty())
        return qTbl;
    const QString qDb = olapQualifiedDatabaseName(catalog, db, kind);
    return qDb + QLatin1Char('.') + qTbl;
}

ConnectionProfile scopeOlapCatalogDatabase(ConnectionProfile profile, const CatalogNode &node) {
    if (node.kind == QLatin1String("externalCatalog")) {
        const QString cat = olapCatalogName(node);
        profile.database = isOlapInternalCatalogName(cat) ? QString{} : encodeOlapCatalogDatabase(cat, {});
        return profile;
    }
    if (node.kind == QLatin1String("externalCatalogDb") ||
        node.kind == QLatin1String("externalCatalogTable")) {
        const QString cat = olapCatalogName(node);
        const QString db = node.database.trimmed().isEmpty() && node.kind == QLatin1String("externalCatalogDb")
                               ? node.object.trimmed()
                               : node.database.trimmed();
        profile.database = encodeOlapCatalogDatabase(cat, db);
        return profile;
    }
    if (node.kind == QLatin1String("database")) {
        profile.database = node.database.trimmed();
        return profile;
    }
    if (!node.database.trimmed().isEmpty()) {
        const QString propCat = node.tableProperties.value(QStringLiteral("catalogName")).toString().trimmed();
        if (!propCat.isEmpty() && !isOlapInternalCatalogName(propCat))
            profile.database = encodeOlapCatalogDatabase(propCat, node.database);
        else
            profile.database = node.database.trimmed();
    }
    return profile;
}

QString buildOlapSwitchCatalogSql(DatabaseKind kind, const QString &catalog) {
    const QString target = isOlapInternalCatalogName(catalog)
                               ? olapDefaultInternalCatalogName(kind)
                               : catalog.trimmed();
    const QString qCat = quoteOlapIdentStrict(target, kind, QStringLiteral("Catalog 名称"));
    if (kind == DatabaseKind::StarRocks)
        return QStringLiteral("SET CATALOG %1;").arg(qCat);
    return QStringLiteral("SWITCH %1;").arg(qCat);
}

QString buildOlapUseDatabaseSql(DatabaseKind kind,
                                const QString &catalog,
                                const QString &database) {
    const QString db = database.trimmed();
    if (!validOlapIdent(db))
        throw std::runtime_error(quesail::trText(QStringLiteral("数据库名称无效或包含非法字符。")).toStdString());
    const QString cat = catalog.trimmed();
    if (!isOlapInternalCatalogName(cat) && !validOlapIdent(cat))
        throw std::runtime_error(quesail::trText(QStringLiteral("Catalog 名称无效或包含非法字符。")).toStdString());
    return QStringLiteral("USE %1;").arg(olapQualifiedDatabaseName(cat, db, kind));
}

QStringList validateOlapCreateCatalogSpec(const OlapCreateCatalogSpec &spec) {
    QStringList errors;
    const QString name = spec.name.trimmed();
    if (!validOlapIdent(name))
        errors << QStringLiteral("Catalog 名称不能为空且不能包含非法控制字符。");
    else if (isOlapInternalCatalogName(name))
        errors << QStringLiteral("不能使用内置保留名称 internal 或 default_catalog。");
    else if (name.contains(QLatin1Char('.')))
        errors << QStringLiteral("Catalog 名称不能包含点号。");

    if (hasControlChars(spec.comment, true))
        errors << QStringLiteral("Catalog 注释不能包含空字符或非法控制字符。");

    bool hasType = !spec.catalogType.trimmed().isEmpty();
    QSet<QString> seenKeys;
    for (int i = 0; i < spec.properties.size(); ++i) {
        const QString key = spec.properties.at(i).first.trimmed();
        const QString val = spec.properties.at(i).second;
        if (key.isEmpty())
            continue;
        if (hasControlChars(key, false) || hasControlChars(val, false)) {
            errors << quesail::trText(QStringLiteral("属性「%1」包含非法控制字符。")).arg(key);
            continue;
        }
        const QString lower = key.toLower();
        if (seenKeys.contains(lower))
            errors << quesail::trText(QStringLiteral("属性键重复：%1。")).arg(key);
        seenKeys.insert(lower);
        if (lower == QLatin1String("type") && !val.trimmed().isEmpty())
            hasType = true;
    }
    if (!hasType)
        errors << QStringLiteral("请指定 Catalog 类型（type 属性）。");
    return errors;
}

QString buildOlapCreateCatalogSql(DatabaseKind kind, const OlapCreateCatalogSpec &spec) {
    if (!validateOlapCreateCatalogSpec(spec).isEmpty())
        return {};
    const QString qName = quoteIdentifier(spec.name.trimmed(), kind);
    QStringList propLines;
    bool wroteType = false;
    for (int i = 0; i < spec.properties.size(); ++i) {
        const QString key = spec.properties.at(i).first.trimmed();
        const QString val = spec.properties.at(i).second.trimmed();
        if (key.isEmpty())
            continue;
        if (key.compare(QLatin1String("type"), Qt::CaseInsensitive) == 0)
            wroteType = true;
        propLines << QStringLiteral("    %1 = %2")
                         .arg(escapeDoubleQuotedProperty(key), escapeDoubleQuotedProperty(val));
    }
    if (!wroteType && !spec.catalogType.trimmed().isEmpty()) {
        propLines.prepend(QStringLiteral("    %1 = %2")
                              .arg(escapeDoubleQuotedProperty(QStringLiteral("type")),
                                   escapeDoubleQuotedProperty(spec.catalogType.trimmed().toLower())));
    }
    QString sql = QStringLiteral("CREATE CATALOG ");
    if (spec.ifNotExists)
        sql += QStringLiteral("IF NOT EXISTS ");
    sql += qName;
    if (!spec.comment.trimmed().isEmpty())
        sql += QStringLiteral("\nCOMMENT ") + escapeSingleQuotedLiteral(spec.comment.trimmed());
    sql += QStringLiteral("\nPROPERTIES (\n") + propLines.join(QStringLiteral(",\n")) + QStringLiteral("\n);");
    return sql;
}

QString buildOlapDropCatalogSql(DatabaseKind kind, const QString &catalog, bool ifExists) {
    const QString trimmed = catalog.trimmed();
    if (isOlapInternalCatalogName(trimmed))
        throw std::runtime_error(quesail::trText(QStringLiteral("内置 Catalog 不能删除。")).toStdString());
    const QString qCat = quoteOlapIdentStrict(trimmed, kind, QStringLiteral("Catalog 名称"));
    return QStringLiteral("DROP CATALOG %1%2;")
        .arg(ifExists ? QStringLiteral("IF EXISTS ") : QString{}, qCat);
}

QString buildOlapRefreshCatalogSql(DatabaseKind kind, const QString &catalog) {
    const QString trimmed = catalog.trimmed();
    if (isOlapInternalCatalogName(trimmed))
        return {};
    const QString qCat = quoteOlapIdentStrict(trimmed, kind, QStringLiteral("Catalog 名称"));
    return QStringLiteral("REFRESH CATALOG %1;").arg(qCat);
}

QString buildOlapCreateDatabaseSql(DatabaseKind kind,
                                   const QString &catalog,
                                   const QString &database,
                                   bool ifNotExists) {
    const QString db = database.trimmed();
    if (!validOlapIdent(db))
        throw std::runtime_error(quesail::trText(QStringLiteral("数据库名称无效或包含非法字符。")).toStdString());
    const QString cat = catalog.trimmed();
    if (!isOlapInternalCatalogName(cat) && !validOlapIdent(cat))
        throw std::runtime_error(quesail::trText(QStringLiteral("Catalog 名称无效或包含非法字符。")).toStdString());
    return QStringLiteral("CREATE DATABASE %1%2;")
        .arg(ifNotExists ? QStringLiteral("IF NOT EXISTS ") : QString{},
             olapQualifiedDatabaseName(cat, db, kind));
}

QString buildOlapDropDatabaseSql(DatabaseKind kind,
                                 const QString &catalog,
                                 const QString &database,
                                 bool ifExists,
                                 bool force) {
    const QString db = database.trimmed();
    if (!validOlapIdent(db))
        throw std::runtime_error(quesail::trText(QStringLiteral("数据库名称无效或包含非法字符。")).toStdString());
    if (isProtectedOlapSystemDatabase(db))
        throw std::runtime_error(quesail::trText(QStringLiteral("系统数据库不能删除。")).toStdString());
    const QString cat = catalog.trimmed();
    if (!isOlapInternalCatalogName(cat) && !validOlapIdent(cat))
        throw std::runtime_error(quesail::trText(QStringLiteral("Catalog 名称无效或包含非法字符。")).toStdString());
    return QStringLiteral("DROP DATABASE %1%2%3;")
        .arg(ifExists ? QStringLiteral("IF EXISTS ") : QString{},
             olapQualifiedDatabaseName(cat, db, kind),
             force ? QStringLiteral(" FORCE") : QString{});
}

QVector<QPair<QString, QString>> olapCatalogPresetProperties(const QString &presetKey) {
    const QString key = presetKey.trimmed().toLower();
    if (key == QLatin1String("iceberg")) {
        return {
            {QStringLiteral("type"), QStringLiteral("iceberg")},
            {QStringLiteral("iceberg.catalog.type"), QStringLiteral("rest")},
            {QStringLiteral("uri"), QStringLiteral("http://127.0.0.1:8181")},
            {QStringLiteral("warehouse"), QStringLiteral("s3://warehouse/iceberg")},
        };
    }
    if (key == QLatin1String("hms") || key == QLatin1String("hive")) {
        return {
            {QStringLiteral("type"), QStringLiteral("hms")},
            {QStringLiteral("hive.metastore.uris"), QStringLiteral("thrift://127.0.0.1:9083")},
        };
    }
    if (key == QLatin1String("jdbc")) {
        return {
            {QStringLiteral("type"), QStringLiteral("jdbc")},
            {QStringLiteral("user"), QStringLiteral("root")},
            {QStringLiteral("password"), QString{}},
            {QStringLiteral("jdbc_url"), QStringLiteral("jdbc:mysql://127.0.0.1:3306")},
            {QStringLiteral("driver_url"), QStringLiteral("mysql-connector-j.jar")},
            {QStringLiteral("driver_class"), QStringLiteral("com.mysql.cj.jdbc.Driver")},
        };
    }
    if (key == QLatin1String("paimon")) {
        return {
            {QStringLiteral("type"), QStringLiteral("paimon")},
            {QStringLiteral("paimon.catalog.type"), QStringLiteral("filesystem")},
            {QStringLiteral("warehouse"), QStringLiteral("s3://warehouse/paimon")},
        };
    }
    if (key == QLatin1String("maxcompute")) {
        return {
            {QStringLiteral("type"), QStringLiteral("max_compute")},
            {QStringLiteral("mc.default.project"), QString{}},
            {QStringLiteral("mc.access_key"), QString{}},
            {QStringLiteral("mc.secret_key"), QString{}},
            {QStringLiteral("mc.endpoint"), QStringLiteral("http://service.cn-hangzhou.maxcompute.aliyun.com/api")},
        };
    }
    return {
        {QStringLiteral("type"), QString{}},
    };
}

} // namespace quesail
