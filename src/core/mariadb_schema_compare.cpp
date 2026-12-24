// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "mariadb_schema_compare.hpp"

#include "quesail/mariadb_ops.hpp"

#include <QHash>
#include <QSet>
#include <algorithm>
#include <stdexcept>

namespace quesail {
namespace {

struct MariaObjectSnap {
    QString kind; // "sequence", "package", "package_body", "table_option"
    QString name;
    QString signature;
    QString createSql;
    QString dropSql;
    bool oracleMode = false;
};

QString normKey(const QString &name, bool caseInsensitive) {
    return caseInsensitive ? name.toCaseFolded() : name;
}

QString normDdl(const QString &sql) {
    return sql.simplified();
}

QueryResult queryMaria(Database &db, const QString &sql, const Cancellation &cancel) {
    if (cancel && cancel->load())
        throw std::runtime_error("操作已停止");
    const QueryResult res = db.execute(sql, QueryLimits{4000, 16 * 1024 * 1024, 1024 * 1024}, cancel);
    if (res.cancelled)
        throw std::runtime_error("操作已停止");
    return res;
}

QHash<QString, MariaObjectSnap> readSequences(Database &db, const QString &schema, bool caseInsensitive, const Cancellation &cancel) {
    QHash<QString, MariaObjectSnap> out;
    const QString sql = QStringLiteral(
        "SELECT TABLE_NAME FROM information_schema.TABLES "
        "WHERE TABLE_SCHEMA = '%1' AND TABLE_TYPE = 'SEQUENCE' ORDER BY TABLE_NAME")
        .arg(mariaDbEscapeStringLiteral(schema));
    const auto listRes = queryMaria(db, sql, cancel);
    if (!listRes.error.isEmpty())
        return out;
    for (const auto &row : listRes.rows) {
        const QString name = row.value(0).toString().trimmed();
        if (name.isEmpty()) continue;
        const QString qName = mariaDbQuoteIdent(name);
        const QString qSchema = mariaDbQuoteIdent(schema);
        const auto ddlRes = queryMaria(db, QStringLiteral("SHOW CREATE SEQUENCE %1.%2").arg(qSchema, qName), cancel);
        QString ddl = (ddlRes.error.isEmpty() && !ddlRes.rows.isEmpty())
            ? ddlRes.rows.at(0).value(1).toString().trimmed()
            : QStringLiteral("CREATE SEQUENCE %1").arg(qName);
        if (!ddl.endsWith(QLatin1Char(';')))
            ddl += QLatin1Char(';');
        MariaObjectSnap snap;
        snap.kind = QStringLiteral("sequence");
        snap.name = name;
        snap.signature = normDdl(ddl);
        snap.createSql = ddl;
        snap.dropSql = QStringLiteral("DROP SEQUENCE IF EXISTS %1;").arg(qName);
        out.insert(normKey(name, caseInsensitive), std::move(snap));
    }
    return out;
}

QHash<QString, MariaObjectSnap> readPackages(Database &db, const QString &schema, bool body, bool caseInsensitive, const Cancellation &cancel) {
    QHash<QString, MariaObjectSnap> out;
    const QString rType = body ? QStringLiteral("PACKAGE BODY") : QStringLiteral("PACKAGE");
    const QString sql = QStringLiteral(
        "SELECT ROUTINE_NAME, SQL_MODE FROM information_schema.ROUTINES "
        "WHERE ROUTINE_SCHEMA = '%1' AND ROUTINE_TYPE = '%2' ORDER BY ROUTINE_NAME")
        .arg(mariaDbEscapeStringLiteral(schema), rType);
    const auto listRes = queryMaria(db, sql, cancel);
    if (!listRes.error.isEmpty())
        return out;
    for (const auto &row : listRes.rows) {
        const QString name = row.value(0).toString().trimmed();
        const QString mode = row.value(1).toString();
        if (name.isEmpty()) continue;
        const QString qName = mariaDbQuoteIdent(name);
        const QString qSchema = mariaDbQuoteIdent(schema);
        const auto ddlRes = queryMaria(db, QStringLiteral("SHOW CREATE %1 %2.%3").arg(rType, qSchema, qName), cancel);
        if (!ddlRes.error.isEmpty() || ddlRes.rows.isEmpty())
            continue;
        QString ddl = ddlRes.rows.at(0).value(2).toString().trimmed();
        if (ddl.isEmpty()) continue;
        const bool isOracle = mode.contains(QStringLiteral("ORACLE"), Qt::CaseInsensitive);
        MariaObjectSnap snap;
        snap.kind = body ? QStringLiteral("package_body") : QStringLiteral("package");
        snap.name = name;
        snap.signature = normDdl(ddl);
        snap.oracleMode = isOracle;
        if (isOracle) {
            snap.createSql = QStringLiteral(
                "SET @OLD_SQL_MODE_CMP=@@SQL_MODE;\n"
                "SET SQL_MODE=CONCAT_WS(',', @@SQL_MODE, 'ORACLE');\n"
                "DELIMITER $$\n%1$$\nDELIMITER ;\n"
                "SET SQL_MODE=@OLD_SQL_MODE_CMP;").arg(ddl);
        } else {
            snap.createSql = QStringLiteral("DELIMITER $$\n%1$$\nDELIMITER ;").arg(ddl);
        }
        snap.dropSql = QStringLiteral("DROP %1 IF EXISTS %2;").arg(rType, qName);
        out.insert(normKey(name, caseInsensitive), std::move(snap));
    }
    return out;
}

QString propVal(const SchemaObjectDiff &diff, const QString &name, bool sourceSide) {
    for (const auto &p : diff.properties) {
        if (p.property == name)
            return sourceSide ? p.sourceValue : p.targetValue;
    }
    return {};
}

void diffObjectMap(const QString &kind,
                   const QHash<QString, MariaObjectSnap> &src,
                   const QHash<QString, MariaObjectSnap> &dst,
                   const SchemaCompareOptions &options,
                   SchemaCompareResult &result) {
    QSet<QString> keys;
    for (auto it = src.cbegin(); it != src.cend(); ++it) keys.insert(it.key());
    for (auto it = dst.cbegin(); it != dst.cend(); ++it) keys.insert(it.key());
    QStringList sortedKeys = keys.values();
    sortedKeys.sort();
    const QString filter = options.nameFilter.trimmed();
    for (const QString &k : sortedKeys) {
        const bool inSrc = src.contains(k);
        const bool inDst = dst.contains(k);
        const auto &ref = inSrc ? src[k] : dst[k];
        if (!filter.isEmpty() && !ref.name.contains(filter, Qt::CaseInsensitive))
            continue;
        SchemaObjectDiff diff;
        diff.objectKind = kind;
        diff.objectName = ref.name;
        diff.sourceSchema = result.sourceSchema;
        diff.targetSchema = result.targetSchema;
        if (inSrc && !inDst) {
            const auto &s = src[k];
            diff.kind = SchemaDiffKind::OnlyInSource;
            diff.properties.push_back({QStringLiteral("DDL"), s.createSql, QString{}});
            diff.properties.push_back({QStringLiteral("SYNC_SQL"), s.createSql, s.dropSql});
            ++result.onlyInSourceCount;
        } else if (!inSrc && inDst) {
            const auto &d = dst[k];
            diff.kind = SchemaDiffKind::OnlyInTarget;
            diff.properties.push_back({QStringLiteral("DDL"), QString{}, d.createSql});
            diff.properties.push_back({QStringLiteral("SYNC_SQL"), d.dropSql, d.createSql});
            ++result.onlyInTargetCount;
        } else {
            const auto &s = src[k];
            const auto &d = dst[k];
            if (s.signature == d.signature) {
                diff.kind = SchemaDiffKind::Identical;
                ++result.identicalCount;
            } else {
                diff.kind = SchemaDiffKind::Modified;
                diff.properties.push_back({QStringLiteral("DDL"), s.createSql, d.createSql});
                diff.properties.push_back({QStringLiteral("SYNC_SQL"),
                                           s.dropSql + QLatin1Char('\n') + s.createSql,
                                           d.dropSql + QLatin1Char('\n') + d.createSql});
                ++result.modifiedCount;
            }
        }
        result.diffs.push_back(std::move(diff));
    }
}

QHash<QString, QStringList> readTableExtendedAttrs(Database &db, const QString &schema, bool caseInsensitive, const Cancellation &cancel) {
    QHash<QString, QStringList> out;
    const QString sql = QStringLiteral(
        "SELECT TABLE_NAME, TABLE_TYPE, ENGINE, CREATE_OPTIONS "
        "FROM information_schema.TABLES WHERE TABLE_SCHEMA = '%1' "
        "AND TABLE_TYPE IN ('BASE TABLE', 'SYSTEM VERSIONED') ORDER BY TABLE_NAME")
        .arg(mariaDbEscapeStringLiteral(schema));
    const auto res = queryMaria(db, sql, cancel);
    if (!res.error.isEmpty())
        return out;
    for (const auto &row : res.rows) {
        const QString name = row.value(0).toString().trimmed();
        if (name.isEmpty()) continue;
        const QString tType = row.value(1).toString().trimmed().toUpper();
        const QString engine = row.value(2).toString().trimmed().toUpper();
        const QString opts = row.value(3).toString().trimmed();
        out.insert(normKey(name, caseInsensitive), QStringList{name, tType, engine, opts});
    }
    return out;
}

} // namespace

void appendMariaDbExtendedSchemaDiffs(Database &sourceDb,
                                      Database &targetDb,
                                      const SchemaCompareOptions &options,
                                      const Cancellation &cancel,
                                      SchemaCompareResult &result) {
    const QString srcSchema = result.sourceSchema.trimmed();
    const QString dstSchema = result.targetSchema.trimmed();
    if (srcSchema.isEmpty() || dstSchema.isEmpty())
        return;

    const bool ci = options.caseInsensitiveNames;
    diffObjectMap(QStringLiteral("sequence"),
                  readSequences(sourceDb, srcSchema, ci, cancel),
                  readSequences(targetDb, dstSchema, ci, cancel),
                  options,
                  result);
    diffObjectMap(QStringLiteral("package"),
                  readPackages(sourceDb, srcSchema, false, ci, cancel),
                  readPackages(targetDb, dstSchema, false, ci, cancel),
                  options,
                  result);
    diffObjectMap(QStringLiteral("package_body"),
                  readPackages(sourceDb, srcSchema, true, ci, cancel),
                  readPackages(targetDb, dstSchema, true, ci, cancel),
                  options,
                  result);

    const auto srcAttrs = readTableExtendedAttrs(sourceDb, srcSchema, ci, cancel);
    const auto dstAttrs = readTableExtendedAttrs(targetDb, dstSchema, ci, cancel);
    const QString filter = options.nameFilter.trimmed();
    QStringList keys = srcAttrs.keys();
    keys.sort();
    for (const QString &k : keys) {
        if (!dstAttrs.contains(k))
            continue;
        const auto s = srcAttrs.value(k);
        const auto d = dstAttrs.value(k);
        if (!filter.isEmpty() && !s.at(0).contains(filter, Qt::CaseInsensitive))
            continue;
        const bool srcVer = (s.at(1) == QLatin1String("SYSTEM VERSIONED"));
        const bool dstVer = (d.at(1) == QLatin1String("SYSTEM VERSIONED"));
        const QString srcEng = s.at(2);
        const QString dstEng = d.at(2);
        const QString srcOpts = s.at(3);
        const QString dstOpts = d.at(3);
        QStringList fwd, rev;
        QVector<SchemaPropertyDiff> props;
        const QString qTbl = mariaDbQuoteIdent(s.at(0));
        if (srcVer != dstVer) {
            fwd << QStringLiteral("ALTER TABLE %1 %2 SYSTEM VERSIONING;").arg(qTbl, srcVer ? QStringLiteral("ADD") : QStringLiteral("DROP"));
            rev << QStringLiteral("ALTER TABLE %1 %2 SYSTEM VERSIONING;").arg(qTbl, dstVer ? QStringLiteral("ADD") : QStringLiteral("DROP"));
            props.push_back({QStringLiteral("SYSTEM_VERSIONING"),
                             srcVer ? QStringLiteral("ON") : QStringLiteral("OFF"),
                             dstVer ? QStringLiteral("ON") : QStringLiteral("OFF")});
        }
        if (!srcEng.isEmpty() && !dstEng.isEmpty() && srcEng != dstEng) {
            fwd << QStringLiteral("ALTER TABLE %1 ENGINE=%2;").arg(qTbl, srcEng);
            rev << QStringLiteral("ALTER TABLE %1 ENGINE=%2;").arg(qTbl, dstEng);
            props.push_back({QStringLiteral("ENGINE"), srcEng, dstEng});
        }
        if (srcOpts.contains(QLatin1String("encrypted"), Qt::CaseInsensitive) !=
            dstOpts.contains(QLatin1String("encrypted"), Qt::CaseInsensitive)) {
            const bool en = srcOpts.contains(QLatin1String("encrypted=yes"), Qt::CaseInsensitive);
            fwd << QStringLiteral("ALTER TABLE %1 ENCRYPTED=%2;").arg(qTbl, en ? QStringLiteral("YES") : QStringLiteral("NO"));
            rev << QStringLiteral("ALTER TABLE %1 ENCRYPTED=%2;").arg(qTbl, en ? QStringLiteral("NO") : QStringLiteral("YES"));
            props.push_back({QStringLiteral("ENCRYPTED"),
                             en ? QStringLiteral("YES") : QStringLiteral("NO"),
                             en ? QStringLiteral("NO") : QStringLiteral("YES")});
        }
        if (!fwd.isEmpty()) {
            SchemaObjectDiff diff;
            diff.objectKind = QStringLiteral("table_option");
            diff.objectName = s.at(0);
            diff.sourceSchema = result.sourceSchema;
            diff.targetSchema = result.targetSchema;
            diff.kind = SchemaDiffKind::Modified;
            props.push_back({QStringLiteral("SYNC_SQL"), fwd.join(QLatin1Char('\n')), rev.join(QLatin1Char('\n'))});
            diff.properties = std::move(props);
            ++result.modifiedCount;
            result.diffs.push_back(std::move(diff));
        }
    }
}

QStringList generateMariaDbExtendedSyncSql(const SchemaCompareResult &result,
                                           const QStringList &selectedObjects,
                                           bool reverseDirection) {
    QSet<QString> selected;
    for (const QString &name : selectedObjects)
        selected.insert(name.trimmed().toCaseFolded());
    const bool filter = !selected.isEmpty();

    auto rankKind = [](const QString &k) -> int {
        if (k == QLatin1String("sequence")) return 0;
        if (k == QLatin1String("table_option")) return 1;
        if (k == QLatin1String("package")) return 2;
        if (k == QLatin1String("package_body")) return 3;
        return 4;
    };

    QVector<SchemaObjectDiff> picked;
    for (const auto &d : result.diffs) {
        if (d.objectKind != QLatin1String("sequence") &&
            d.objectKind != QLatin1String("package") &&
            d.objectKind != QLatin1String("package_body") &&
            d.objectKind != QLatin1String("table_option"))
            continue;
        if (d.kind == SchemaDiffKind::Identical)
            continue;
        if (filter && !selected.contains(d.objectName.trimmed().toCaseFolded()))
            continue;
        picked.append(d);
    }
    std::stable_sort(picked.begin(), picked.end(),
                     [&](const SchemaObjectDiff &a, const SchemaObjectDiff &b) {
                         return rankKind(a.objectKind) < rankKind(b.objectKind);
                     });

    QStringList out;
    for (const auto &d : picked) {
        const QString stmt = propVal(d, QStringLiteral("SYNC_SQL"), !reverseDirection).trimmed();
        if (!stmt.isEmpty())
            out << stmt;
    }
    return out;
}

} // namespace quesail
