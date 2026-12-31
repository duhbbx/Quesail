// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "table_column_type_meta.hpp"

#include <QHash>
#include <QRegularExpression>
#include <QSet>

namespace quesail::design {
namespace {

using K = DatabaseKind;

QString sqlLit(const QString &value) {
    QString out = value;
    out.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QLatin1Char('\'') + out + QLatin1Char('\'');
}

QString oidInList(const QSet<QString> &oids) {
    static const QRegularExpression digitsOnly(QStringLiteral(R"(^\d+$)"));
    QStringList safe;
    for (const QString &oid : oids) {
        if (digitsOnly.match(oid).hasMatch())
            safe.append(oid);
    }
    safe.sort();
    return safe.join(QStringLiteral(", "));
}

QString stripCheckKeyword(QString expr) {
    static const QRegularExpression checkPrefix(
        QStringLiteral(R"(^\s*CHECK\b\s*)"), QRegularExpression::CaseInsensitiveOption);
    expr.remove(checkPrefix);
    return expr.trimmed();
}

QueryResult bestEffortQuery(Database &db, const QString &sql, const Cancellation &cancel) {
    if (cancel && cancel->load())
        return {};
    QueryLimits limits;
    limits.maxRows = 2048;
    limits.maxBytes = 2 * 1024 * 1024;
    limits.maxCellBytes = 65536;
    auto res = db.execute(sql, limits, cancel);
    if (res.cancelled || !res.error.isEmpty())
        return {};
    return res;
}

void enrichPostgresFamily(Database &db, TableDefinition &table, const Cancellation &cancel) {
    QString schema = table.node.schema;
    if (schema.isEmpty()) {
        const auto cur = bestEffortQuery(db, QStringLiteral("SELECT current_schema()"), cancel);
        schema = cur.rows.value(0).value(0).toString();
    }
    if (schema.isEmpty() || table.node.object.isEmpty())
        return;

    QHash<QString, int> colIndex;
    for (int i = 0; i < int(table.columns.size()); ++i)
        colIndex.insert(table.columns[i].name, i);

    const QString attrSql = QStringLiteral(
        "SELECT a.attname, pg_catalog.format_type(a.atttypid, a.atttypmod), t.typtype::text, "
        "CASE WHEN t.typtype = 'd' THEN pg_catalog.format_type(t.typbasetype, t.typtypmod) ELSE '' END, "
        "t.oid::text, t.typbasetype::text, t.typrelid::text, t.typnotnull::int "
        "FROM pg_catalog.pg_attribute a "
        "JOIN pg_catalog.pg_class c ON c.oid = a.attrelid "
        "JOIN pg_catalog.pg_namespace n ON n.oid = c.relnamespace "
        "JOIN pg_catalog.pg_type t ON t.oid = a.atttypid "
        "WHERE n.nspname = %1 AND c.relname = %2 AND a.attnum > 0 AND NOT a.attisdropped "
        "ORDER BY a.attnum").arg(sqlLit(schema), sqlLit(table.node.object));

    const auto attrs = bestEffortQuery(db, attrSql, cancel);
    if (attrs.rows.isEmpty())
        return;

    QSet<QString> domainOids;
    QSet<QString> enumOids;
    QSet<QString> compositeRelIds;
    QHash<QString, QVector<int>> colsByDomainOid;
    QHash<QString, QVector<int>> colsByEnumOid;
    QHash<QString, QVector<int>> colsByCompositeRelId;

    for (const auto &row : attrs.rows) {
        if (row.size() < 8)
            continue;
        const QString colName = row.at(0).toString();
        const int idx = colIndex.value(colName, -1);
        if (idx < 0)
            continue;
        auto &col = table.columns[idx];
        const QString formattedType = row.at(1).toString().trimmed();
        const QString typType = row.at(2).toString().trimmed().toLower();
        const QString baseFormattedType = row.at(3).toString().trimmed();
        const QString typeOid = row.at(4).toString().trimmed();
        const QString baseTypeOid = row.at(5).toString().trimmed();
        const QString relId = row.at(6).toString().trimmed();
        const bool typNotNull = row.at(7).toInt() != 0;

        if (!formattedType.isEmpty())
            col.catalogTypeCastName = formattedType;

        if (typType == QLatin1String("d")) {
            if (!baseFormattedType.isEmpty())
                col.resolvedBaseType = baseFormattedType;
            if (typNotNull)
                col.nullable = false;
            if (!typeOid.isEmpty()) {
                domainOids.insert(typeOid);
                colsByDomainOid[typeOid].append(idx);
            }
            if (!baseTypeOid.isEmpty() && baseTypeOid != QLatin1String("0")) {
                enumOids.insert(baseTypeOid);
                colsByEnumOid[baseTypeOid].append(idx);
            }
        } else if (typType == QLatin1String("e")) {
            if (!typeOid.isEmpty()) {
                enumOids.insert(typeOid);
                colsByEnumOid[typeOid].append(idx);
            }
        } else if (typType == QLatin1String("c")) {
            if (!relId.isEmpty() && relId != QLatin1String("0")) {
                compositeRelIds.insert(relId);
                colsByCompositeRelId[relId].append(idx);
            }
        }
    }

    if (!domainOids.isEmpty()) {
        const QString inList = oidInList(domainOids);
        if (!inList.isEmpty()) {
            const QString checkSql = QStringLiteral(
                "SELECT contypid::text, pg_catalog.pg_get_constraintdef(oid) "
                "FROM pg_catalog.pg_constraint "
                "WHERE contype = 'c' AND contypid IN (%1) ORDER BY conname").arg(inList);
            const auto checks = bestEffortQuery(db, checkSql, cancel);
            QHash<QString, QStringList> exprsByDomain;
            for (const auto &row : checks.rows) {
                if (row.size() < 2)
                    continue;
                const QString domOid = row.at(0).toString().trimmed();
                const QString expr = stripCheckKeyword(row.at(1).toString());
                if (!expr.isEmpty())
                    exprsByDomain[domOid].append(expr);
            }
            for (auto it = exprsByDomain.constBegin(); it != exprsByDomain.constEnd(); ++it) {
                const QString combined = it.value().join(QStringLiteral(" AND "));
                for (int idx : colsByDomainOid.value(it.key()))
                    table.columns[idx].domainCheckExpression = combined;
            }
        }
    }

    if (!enumOids.isEmpty()) {
        const QString inList = oidInList(enumOids);
        if (!inList.isEmpty()) {
            const QString enumSql = QStringLiteral(
                "SELECT enumtypid::text, enumlabel FROM pg_catalog.pg_enum "
                "WHERE enumtypid IN (%1) ORDER BY enumtypid, enumsortorder").arg(inList);
            const auto enums = bestEffortQuery(db, enumSql, cancel);
            QHash<QString, QStringList> labelsByOid;
            for (const auto &row : enums.rows) {
                if (row.size() < 2)
                    continue;
                labelsByOid[row.at(0).toString().trimmed()].append(row.at(1).toString());
            }
            for (auto it = labelsByOid.constBegin(); it != labelsByOid.constEnd(); ++it) {
                for (int idx : colsByEnumOid.value(it.key()))
                    table.columns[idx].enumValues = it.value();
            }
        }
    }

    if (!compositeRelIds.isEmpty()) {
        const QString inList = oidInList(compositeRelIds);
        if (!inList.isEmpty()) {
            const QString compSql = QStringLiteral(
                "SELECT a.attrelid::text, a.attname, pg_catalog.format_type(a.atttypid, a.atttypmod), "
                "a.attnotnull::int, t.typtype::text, "
                "CASE WHEN t.typtype = 'd' THEN pg_catalog.format_type(t.typbasetype, t.typtypmod) ELSE '' END, "
                "t.oid::text "
                "FROM pg_catalog.pg_attribute a "
                "JOIN pg_catalog.pg_type t ON t.oid = a.atttypid "
                "WHERE a.attrelid IN (%1) AND a.attnum > 0 AND NOT a.attisdropped "
                "ORDER BY a.attrelid, a.attnum").arg(inList);
            const auto comps = bestEffortQuery(db, compSql, cancel);
            QSet<QString> memberEnumOids;
            QHash<QString, QVector<QPair<int, int>>> memberEnumTargets; // enumOid -> [(colIdx, fieldIdx)]
            QHash<QString, QVector<TableColumnCompositeField>> fieldsByRel;
            for (const auto &row : comps.rows) {
                if (row.size() < 7)
                    continue;
                const QString relId = row.at(0).toString().trimmed();
                TableColumnCompositeField field;
                field.name = row.at(1).toString();
                field.type = row.at(2).toString().trimmed();
                field.nullable = row.at(3).toInt() == 0;
                const QString memberTypType = row.at(4).toString().trimmed().toLower();
                if (memberTypType == QLatin1String("d"))
                    field.resolvedBaseType = row.at(5).toString().trimmed();
                const int fieldPos = int(fieldsByRel[relId].size());
                fieldsByRel[relId].append(std::move(field));
                if (memberTypType == QLatin1String("e")) {
                    const QString enumOid = row.at(6).toString().trimmed();
                    if (!enumOid.isEmpty()) {
                        memberEnumOids.insert(enumOid);
                        for (int colIdx : colsByCompositeRelId.value(relId))
                            memberEnumTargets[enumOid].append(qMakePair(colIdx, fieldPos));
                    }
                }
            }
            for (auto it = fieldsByRel.constBegin(); it != fieldsByRel.constEnd(); ++it) {
                for (int colIdx : colsByCompositeRelId.value(it.key()))
                    table.columns[colIdx].compositeFields = it.value();
            }
            if (!memberEnumOids.isEmpty()) {
                const QString enumIn = oidInList(memberEnumOids);
                if (!enumIn.isEmpty()) {
                    const QString enumSql = QStringLiteral(
                        "SELECT enumtypid::text, enumlabel FROM pg_catalog.pg_enum "
                        "WHERE enumtypid IN (%1) ORDER BY enumtypid, enumsortorder").arg(enumIn);
                    const auto enums = bestEffortQuery(db, enumSql, cancel);
                    QHash<QString, QStringList> labelsByOid;
                    for (const auto &row : enums.rows) {
                        if (row.size() < 2)
                            continue;
                        labelsByOid[row.at(0).toString().trimmed()].append(row.at(1).toString());
                    }
                    for (auto it = labelsByOid.constBegin(); it != labelsByOid.constEnd(); ++it) {
                        for (const auto &target : memberEnumTargets.value(it.key())) {
                            if (target.first >= 0 && target.first < int(table.columns.size()) &&
                                target.second >= 0 &&
                                target.second < int(table.columns[target.first].compositeFields.size())) {
                                table.columns[target.first].compositeFields[target.second].enumValues = it.value();
                            }
                        }
                    }
                }
            }
        }
    }
}

void enrichSqlServerAliasTypes(Database &db, const ConnectionProfile &profile,
                               TableDefinition &table, const Cancellation &cancel) {
    QHash<QString, int> colIndex;
    for (int i = 0; i < int(table.columns.size()); ++i)
        colIndex.insert(table.columns[i].name, i);

    const QString qualified = tableQualifiedName(profile, table.node);
    const QString sql = QStringLiteral(
        "SELECT c.name, st.name, c.max_length, c.precision, c.scale "
        "FROM sys.columns c "
        "JOIN sys.types ut ON ut.user_type_id = c.user_type_id "
        "JOIN sys.types st ON st.user_type_id = ut.system_type_id "
        "WHERE c.object_id = OBJECT_ID(%1) AND ut.is_user_defined = 1 AND ut.is_table_type = 0")
        .arg(sqlLit(qualified));
    const auto res = bestEffortQuery(db, sql, cancel);
    for (const auto &row : res.rows) {
        if (row.size() < 5)
            continue;
        const int idx = colIndex.value(row.at(0).toString(), -1);
        if (idx < 0)
            continue;
        QString base = row.at(1).toString().trimmed();
        const QString lower = base.toLower();
        if (QStringList{QStringLiteral("varchar"), QStringLiteral("nvarchar"),
                        QStringLiteral("char"), QStringLiteral("nchar"),
                        QStringLiteral("binary"), QStringLiteral("varbinary")}.contains(lower)) {
            const int len = row.at(2).toInt();
            base += QLatin1Char('(') +
                (len == -1 ? QStringLiteral("MAX") : QString::number(len / (lower.startsWith(QLatin1Char('n')) ? 2 : 1))) +
                QLatin1Char(')');
        } else if (lower == QLatin1String("decimal") || lower == QLatin1String("numeric")) {
            base += QLatin1Char('(') + row.at(3).toString() + QLatin1Char(',') + row.at(4).toString() + QLatin1Char(')');
        }
        table.columns[idx].resolvedBaseType = base;
    }
}

void enrichDuckDbEnumTypes(Database &db, TableDefinition &table, const Cancellation &cancel) {
    bool needsLookup = false;
    for (const auto &col : table.columns) {
        const QString t = col.type.trimmed();
        if (!t.isEmpty() && !t.contains(QLatin1Char('(')) && col.enumValues.isEmpty()) {
            const QString upper = t.toUpper();
            if (upper != QLatin1String("INTEGER") && upper != QLatin1String("BIGINT") &&
                upper != QLatin1String("VARCHAR") && upper != QLatin1String("TEXT") &&
                upper != QLatin1String("BOOLEAN") && upper != QLatin1String("DOUBLE") &&
                upper != QLatin1String("FLOAT") && upper != QLatin1String("DATE") &&
                upper != QLatin1String("TIME") && upper != QLatin1String("TIMESTAMP") &&
                upper != QLatin1String("UUID") && upper != QLatin1String("BLOB") &&
                upper != QLatin1String("JSON")) {
                needsLookup = true;
                break;
            }
        }
    }
    if (!needsLookup)
        return;

    const auto res = bestEffortQuery(
        db, QStringLiteral("SELECT type_name, logical_type, labels::VARCHAR FROM duckdb_types() WHERE logical_type = 'ENUM'"), cancel);
    QHash<QString, QStringList> enumMap;
    for (const auto &row : res.rows) {
        if (row.size() < 3)
            continue;
        const QString name = row.at(0).toString().trimmed();
        QString raw = row.at(2).toString().trimmed();
        if (raw.startsWith(QLatin1Char('[')) && raw.endsWith(QLatin1Char(']')))
            raw = raw.mid(1, int(raw.size()) - 2);
        QStringList labels;
        for (QString part : raw.split(QLatin1Char(','), Qt::SkipEmptyParts)) {
            part = part.trimmed();
            if (part.size() >= 2 && ((part.startsWith(QLatin1Char('\'')) && part.endsWith(QLatin1Char('\''))) ||
                                     (part.startsWith(QLatin1Char('"')) && part.endsWith(QLatin1Char('"'))))) {
                part = part.mid(1, int(part.size()) - 2);
            }
            if (!part.isEmpty())
                labels.append(part);
        }
        if (!name.isEmpty() && !labels.isEmpty())
            enumMap.insert(name.toLower(), labels);
    }
    if (enumMap.isEmpty())
        return;
    for (auto &col : table.columns) {
        if (!col.enumValues.isEmpty())
            continue;
        const auto it = enumMap.constFind(col.type.trimmed().toLower());
        if (it != enumMap.constEnd())
            col.enumValues = it.value();
    }
}

} // namespace

void enrichTableColumnTypeMetadata(Database &db, const ConnectionProfile &profile,
                                   TableDefinition &table, const Cancellation &cancel) {
    if (table.columns.isEmpty() || table.node.object.isEmpty())
        return;
    try {
        const K k = profile.driver;
        if (usesPostgresCompatibleSql(k))
            enrichPostgresFamily(db, table, cancel);
        else if (k == K::SQLServer)
            enrichSqlServerAliasTypes(db, profile, table, cancel);
        else if (k == K::DuckDb)
            enrichDuckDbEnumTypes(db, table, cancel);
    } catch (...) {
        // Best-effort enrichment must never break table loading.
    }
}

} // namespace quesail::design
