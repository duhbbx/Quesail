// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "firebird_schema_compare.hpp"

#include "firebird_table_design_ext.hpp"
#include "quesail/database_sql.hpp"

#include <QHash>
#include <QRegularExpression>
#include <QSet>
#include <algorithm>
#include <stdexcept>

namespace quesail {
namespace {

struct FbObjectSnapshot {
    QString kind; // "domain", "exception", "sequence", "package"
    QString name;
    QString signature;
    QString createSql;
    QString bodySql;
};

QString fbQuote(const QString &name) {
    return quoteIdentifier(name, DatabaseKind::Firebird);
}

QString fbLit(QString value) {
    value.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QLatin1Char('\'') + value + QLatin1Char('\'');
}

QString normKey(const QString &name, bool caseInsensitive) {
    return caseInsensitive ? name.toCaseFolded() : name;
}

QString normBody(const QString &text) {
    return text.simplified();
}

QueryResult queryFb(Database &db, const QString &sql, const Cancellation &cancel) {
    if (cancel && cancel->load())
        throw std::runtime_error("操作已停止");
    const auto res = db.execute(sql, {4000, 16 * 1024 * 1024, 65536}, cancel);
    if (res.cancelled)
        throw std::runtime_error("操作已停止");
    if (!res.error.isEmpty())
        throw std::runtime_error(res.error.toStdString());
    return res;
}

QHash<QString, FbObjectSnapshot> readDomains(Database &db, bool caseInsensitive, const Cancellation &cancel) {
    QHash<QString, FbObjectSnapshot> out;
    const auto domains = readFirebirdUserDomains(db, cancel);
    for (const auto &d : domains) {
        QString ddl = QStringLiteral("CREATE DOMAIN %1 AS %2").arg(fbQuote(d.name), d.baseType);
        const bool isStringLike = d.baseType.startsWith(QLatin1String("CHAR"), Qt::CaseInsensitive) ||
                                  d.baseType.startsWith(QLatin1String("VARCHAR"), Qt::CaseInsensitive) ||
                                  d.baseType.startsWith(QLatin1String("BLOB SUB_TYPE TEXT"), Qt::CaseInsensitive);
        if (isStringLike && !d.charset.isEmpty() &&
            !d.baseType.contains(QLatin1String("CHARACTER SET"), Qt::CaseInsensitive))
            ddl += QStringLiteral(" CHARACTER SET %1").arg(d.charset);
        if (!d.defaultExpression.isEmpty())
            ddl += QStringLiteral(" DEFAULT %1").arg(d.defaultExpression);
        if (d.notNull)
            ddl += QStringLiteral(" NOT NULL");
        if (!d.checkExpression.isEmpty()) {
            const QString chk = d.checkExpression.startsWith(QLatin1String("CHECK"), Qt::CaseInsensitive)
                                    ? d.checkExpression
                                    : QStringLiteral("CHECK (%1)").arg(d.checkExpression);
            ddl += QLatin1Char(' ') + chk;
        }
        if (isStringLike && !d.collation.isEmpty())
            ddl += QStringLiteral(" COLLATE %1").arg(d.collation);
        ddl += QLatin1Char(';');

        FbObjectSnapshot snap;
        snap.kind = QStringLiteral("domain");
        snap.name = d.name;
        snap.signature = normBody(ddl);
        snap.createSql = ddl;
        out.insert(normKey(d.name, caseInsensitive), std::move(snap));
    }
    return out;
}

QHash<QString, FbObjectSnapshot> readExceptions(Database &db, bool caseInsensitive, const Cancellation &cancel) {
    QHash<QString, FbObjectSnapshot> out;
    const auto res = queryFb(
        db,
        QStringLiteral("SELECT TRIM(TRAILING FROM RDB$EXCEPTION_NAME), RDB$MESSAGE "
                       "FROM RDB$EXCEPTIONS "
                       "WHERE COALESCE(RDB$SYSTEM_FLAG, 0) = 0 "
                       "ORDER BY 1"),
        cancel);
    for (const auto &row : res.rows) {
        const QString name = row.value(0).toString().trimmed();
        if (name.isEmpty())
            continue;
        const QString msg = row.value(1).toString();
        FbObjectSnapshot snap;
        snap.kind = QStringLiteral("exception");
        snap.name = name;
        snap.signature = msg;
        snap.createSql = QStringLiteral("CREATE OR ALTER EXCEPTION %1 %2;").arg(fbQuote(name), fbLit(msg));
        out.insert(normKey(name, caseInsensitive), std::move(snap));
    }
    return out;
}

QHash<QString, FbObjectSnapshot> readSequences(Database &db, bool caseInsensitive, const Cancellation &cancel) {
    QHash<QString, FbObjectSnapshot> out;
    const auto res = queryFb(
        db,
        QStringLiteral("SELECT TRIM(TRAILING FROM RDB$GENERATOR_NAME), "
                       "COALESCE(RDB$INITIAL_VALUE, 0), COALESCE(RDB$GENERATOR_INCREMENT, 1) "
                       "FROM RDB$GENERATORS "
                       "WHERE COALESCE(RDB$SYSTEM_FLAG, 0) = 0 "
                       "ORDER BY 1"),
        cancel);
    for (const auto &row : res.rows) {
        const QString name = row.value(0).toString().trimmed();
        if (name.isEmpty())
            continue;
        const qlonglong startVal = row.value(1).toLongLong();
        const qlonglong incVal = row.value(2).toLongLong();
        FbObjectSnapshot snap;
        snap.kind = QStringLiteral("sequence");
        snap.name = name;
        snap.signature = QStringLiteral("START=%1 INCREMENT=%2").arg(startVal).arg(incVal);
        snap.createSql = QStringLiteral("CREATE SEQUENCE %1 START WITH %2 INCREMENT BY %3;")
                             .arg(fbQuote(name))
                             .arg(startVal)
                             .arg(incVal);
        out.insert(normKey(name, caseInsensitive), std::move(snap));
    }
    return out;
}

QHash<QString, FbObjectSnapshot> readPackages(Database &db, bool caseInsensitive, const Cancellation &cancel) {
    QHash<QString, FbObjectSnapshot> out;
    const auto res = queryFb(
        db,
        QStringLiteral("SELECT TRIM(TRAILING FROM RDB$PACKAGE_NAME), "
                       "RDB$PACKAGE_HEADER_SOURCE, RDB$PACKAGE_BODY_SOURCE "
                       "FROM RDB$PACKAGES "
                       "WHERE COALESCE(RDB$SYSTEM_FLAG, 0) = 0 "
                       "ORDER BY 1"),
        cancel);
    for (const auto &row : res.rows) {
        const QString name = row.value(0).toString().trimmed();
        if (name.isEmpty())
            continue;
        const QString headerSrc = row.value(1).toString().trimmed();
        const QString bodySrc = row.value(2).toString().trimmed();
        const QString qName = fbQuote(name);
        FbObjectSnapshot snap;
        snap.kind = QStringLiteral("package");
        snap.name = name;
        snap.createSql = QStringLiteral("CREATE OR ALTER PACKAGE %1 AS\n%2").arg(qName, headerSrc);
        if (!bodySrc.isEmpty())
            snap.bodySql = QStringLiteral("RECREATE PACKAGE BODY %1 AS\n%2").arg(qName, bodySrc);
        snap.signature = normBody(headerSrc) + QStringLiteral("\n--\n") + normBody(bodySrc);
        out.insert(normKey(name, caseInsensitive), std::move(snap));
    }
    return out;
}

bool matchesFilter(const QString &name, const QString &filter) {
    const QString trimmed = filter.trimmed();
    return trimmed.isEmpty() || name.contains(trimmed, Qt::CaseInsensitive);
}

void diffKind(const QHash<QString, FbObjectSnapshot> &src,
              const QHash<QString, FbObjectSnapshot> &dst,
              const SchemaCompareOptions &options,
              SchemaCompareResult &result) {
    QSet<QString> keys;
    for (auto it = src.cbegin(); it != src.cend(); ++it)
        keys.insert(it.key());
    for (auto it = dst.cbegin(); it != dst.cend(); ++it)
        keys.insert(it.key());

    QStringList sorted = keys.values();
    std::sort(sorted.begin(), sorted.end());

    for (const QString &key : sorted) {
        const bool inSrc = src.contains(key);
        const bool inDst = dst.contains(key);
        const auto &ref = inSrc ? src[key] : dst[key];
        if (!matchesFilter(ref.name, options.nameFilter))
            continue;

        SchemaObjectDiff diff;
        diff.objectKind = ref.kind;
        diff.objectName = ref.name;
        diff.sourceSchema = result.sourceSchema;
        diff.targetSchema = result.targetSchema;

        if (inSrc && !inDst) {
            diff.kind = SchemaDiffKind::OnlyInSource;
            diff.properties.push_back({QStringLiteral("DDL"), src[key].createSql, QString{}});
            if (!src[key].bodySql.isEmpty())
                diff.properties.push_back({QStringLiteral("BODY_DDL"), src[key].bodySql, QString{}});
            ++result.onlyInSourceCount;
        } else if (!inSrc && inDst) {
            diff.kind = SchemaDiffKind::OnlyInTarget;
            diff.properties.push_back({QStringLiteral("DDL"), QString{}, dst[key].createSql});
            if (!dst[key].bodySql.isEmpty())
                diff.properties.push_back({QStringLiteral("BODY_DDL"), QString{}, dst[key].bodySql});
            ++result.onlyInTargetCount;
        } else if (src[key].signature == dst[key].signature) {
            diff.kind = SchemaDiffKind::Identical;
            ++result.identicalCount;
        } else {
            diff.kind = SchemaDiffKind::Modified;
            diff.properties.push_back({QStringLiteral("DDL"), src[key].createSql, dst[key].createSql});
            if (!src[key].bodySql.isEmpty() || !dst[key].bodySql.isEmpty())
                diff.properties.push_back({QStringLiteral("BODY_DDL"), src[key].bodySql, dst[key].bodySql});
            ++result.modifiedCount;
        }
        result.diffs.push_back(std::move(diff));
    }
}

QString propertyValue(const SchemaObjectDiff &diff, const QString &prop, bool sourceSide) {
    for (const auto &p : diff.properties) {
        if (p.property == prop)
            return sourceSide ? p.sourceValue : p.targetValue;
    }
    return {};
}

QString dropSqlForKind(const QString &kind, const QString &name) {
    const QString qName = fbQuote(name);
    if (kind == QLatin1String("domain"))
        return QStringLiteral("DROP DOMAIN %1;").arg(qName);
    if (kind == QLatin1String("exception"))
        return QStringLiteral("DROP EXCEPTION %1;").arg(qName);
    if (kind == QLatin1String("sequence"))
        return QStringLiteral("DROP SEQUENCE %1;").arg(qName);
    if (kind == QLatin1String("package"))
        return QStringLiteral("DROP PACKAGE %1;").arg(qName);
    return {};
}

} // namespace

void appendFirebirdExtendedSchemaDiffs(Database &sourceDb,
                                       Database &targetDb,
                                       const SchemaCompareOptions &options,
                                       const Cancellation &cancel,
                                       SchemaCompareResult &result) {
    const bool ci = options.caseInsensitiveNames;
    diffKind(readDomains(sourceDb, ci, cancel), readDomains(targetDb, ci, cancel), options, result);
    diffKind(readExceptions(sourceDb, ci, cancel), readExceptions(targetDb, ci, cancel), options, result);
    diffKind(readSequences(sourceDb, ci, cancel), readSequences(targetDb, ci, cancel), options, result);
    diffKind(readPackages(sourceDb, ci, cancel), readPackages(targetDb, ci, cancel), options, result);
}

QStringList generateFirebirdExtendedSyncSql(const SchemaCompareResult &result,
                                            const QStringList &selectedObjects,
                                            bool reverseDirection) {
    QSet<QString> selectedSet;
    for (const auto &obj : selectedObjects)
        selectedSet.insert(obj);

    QStringList dropPackages, dropSequences, dropExceptions, dropDomains;
    QStringList upsertDomains, upsertExceptions, upsertSequences, upsertPackages;

    for (const auto &diff : result.diffs) {
        const QString &k = diff.objectKind;
        if (k != QLatin1String("domain") && k != QLatin1String("exception") &&
            k != QLatin1String("sequence") && k != QLatin1String("package"))
            continue;
        if (diff.kind == SchemaDiffKind::Identical)
            continue;
        if (!selectedSet.contains(diff.objectName))
            continue;

        SchemaDiffKind eff = diff.kind;
        if (reverseDirection) {
            if (eff == SchemaDiffKind::OnlyInSource)
                eff = SchemaDiffKind::OnlyInTarget;
            else if (eff == SchemaDiffKind::OnlyInTarget)
                eff = SchemaDiffKind::OnlyInSource;
        }
        const bool readSource = !reverseDirection;
        if (eff == SchemaDiffKind::OnlyInTarget) {
            const QString stmt = dropSqlForKind(k, diff.objectName);
            if (k == QLatin1String("package"))
                dropPackages << stmt;
            else if (k == QLatin1String("sequence"))
                dropSequences << stmt;
            else if (k == QLatin1String("exception"))
                dropExceptions << stmt;
            else if (k == QLatin1String("domain"))
                dropDomains << stmt;
        } else if (eff == SchemaDiffKind::OnlyInSource || eff == SchemaDiffKind::Modified) {
            const QString ddl = propertyValue(diff, QStringLiteral("DDL"), readSource);
            const QString bodyDdl = propertyValue(diff, QStringLiteral("BODY_DDL"), readSource);
            if (k == QLatin1String("domain")) {
                if (eff == SchemaDiffKind::Modified)
                    upsertDomains << (QStringLiteral("-- Review alter/recreate for Firebird domain ") + fbQuote(diff.objectName));
                if (!ddl.isEmpty())
                    upsertDomains << ddl;
            } else if (k == QLatin1String("exception")) {
                if (!ddl.isEmpty())
                    upsertExceptions << ddl;
            } else if (k == QLatin1String("sequence")) {
                if (eff == SchemaDiffKind::Modified)
                    upsertSequences << dropSqlForKind(k, diff.objectName);
                if (!ddl.isEmpty())
                    upsertSequences << ddl;
            } else if (k == QLatin1String("package")) {
                if (!ddl.isEmpty())
                    upsertPackages << ddl;
                if (!bodyDdl.isEmpty())
                    upsertPackages << bodyDdl;
            }
        }
    }

    QStringList out;
    out << dropPackages << dropSequences << dropExceptions << dropDomains
        << upsertDomains << upsertExceptions << upsertSequences << upsertPackages;
    return out;
}

} // namespace quesail
