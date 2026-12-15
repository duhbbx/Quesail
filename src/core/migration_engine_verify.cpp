#include "migration_engine_internal.hpp"

namespace quesail {
namespace migration_detail {

QString normalizeTimestampLikeString(const QString &raw) {
    const QString trimmed = raw.trimmed();
    static const QRegularExpression dtRx(
        QStringLiteral("^(\\d{4}-\\d{2}-\\d{2})[T ](\\d{2}:\\d{2}:\\d{2})(?:\\.(\\d+))?(Z|[+-]\\d{2}:?\\d{2})?$"),
        QRegularExpression::CaseInsensitiveOption);
    if (const auto m = dtRx.match(trimmed); m.hasMatch()) {
        QString frac = m.captured(3);
        while (frac.endsWith(QLatin1Char('0')))
            frac.chop(1);
        QString out = m.captured(1) + QLatin1Char(' ') + m.captured(2);
        if (!frac.isEmpty())
            out += QLatin1Char('.') + frac;
        if (!m.captured(4).isEmpty())
            out += m.captured(4).toUpper();
        return out;
    }
    static const QRegularExpression timeRx(
        QStringLiteral("^(\\d{2}:\\d{2}:\\d{2})(?:\\.(\\d+))?$"));
    if (const auto m = timeRx.match(trimmed); m.hasMatch()) {
        QString frac = m.captured(2);
        while (frac.endsWith(QLatin1Char('0')))
            frac.chop(1);
        QString out = m.captured(1);
        if (!frac.isEmpty())
            out += QLatin1Char('.') + frac;
        return out;
    }
    return trimmed;
}


bool compareNormalizedVariants(const QVariant &a, const QVariant &b) {
    if ((!a.isValid() || a.isNull()) && (!b.isValid() || b.isNull()))
        return true;
    if ((!a.isValid() || a.isNull()) != (!b.isValid() || b.isNull()))
        return false;
    if (a == b)
        return true;
    auto normStr = [](const QVariant &v) -> QString {
        if (v.userType() == QMetaType::Bool)
            return v.toBool() ? QStringLiteral("1") : QStringLiteral("0");
        if (v.userType() == QMetaType::QDateTime)
            return normalizeTimestampLikeString(v.toDateTime().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss.zzz")));
        if (v.userType() == QMetaType::QDate)
            return v.toDate().toString(QStringLiteral("yyyy-MM-dd"));
        if (v.userType() == QMetaType::QTime)
            return normalizeTimestampLikeString(v.toTime().toString(QStringLiteral("HH:mm:ss.zzz")));
        if (v.userType() == QMetaType::QByteArray)
            return QString::fromLatin1(v.toByteArray().toHex());
        return normalizeTimestampLikeString(v.toString());
    };
    const QString sa = normStr(a);
    const QString sb = normStr(b);
    if (sa == sb)
        return true;
    bool okA = false, okB = false;
    const double da = sa.toDouble(&okA);
    const double db = sb.toDouble(&okB);
    if (okA && okB)
        return std::abs(da - db) <= 1e-9 * qMax(1.0, qMax(std::abs(da), std::abs(db)));
    if ((sa.compare(QStringLiteral("true"), Qt::CaseInsensitive) == 0 && sb == QLatin1String("1")) ||
        (sa.compare(QStringLiteral("false"), Qt::CaseInsensitive) == 0 && sb == QLatin1String("0")) ||
        (sb.compare(QStringLiteral("true"), Qt::CaseInsensitive) == 0 && sa == QLatin1String("1")) ||
        (sb.compare(QStringLiteral("false"), Qt::CaseInsensitive) == 0 && sa == QLatin1String("0"))) {
        return true;
    }
    return false;
}


} // namespace migration_detail

using namespace quesail::migration_detail;

static QString resultDetail(const MigrationObjectResult &obj) {
    const auto summary = semanticAuditSummary(obj.semanticAudit);
    if (summary.isEmpty())
        return obj.errorSummary;
    return obj.errorSummary.isEmpty() ? summary : quesail::trText(QStringLiteral("%1；%2")).arg(obj.errorSummary, summary);
}


static void verifyPlannedIndexes(Database &db, const ConnectionProfile &target, const CatalogNode &node,
                                 const MigrationObjectPlan &table, bool tableExists, Qt::CaseSensitivity cs,
                                 const Cancellation &cancel, PostMigrationVerification &out) {
    // One bounded metadata read per table, regardless of the number of indexes.
    TableDefinition catalog;
    catalog.node = node;
    catalog.columns = table.tablePlan.targetDefinition.columns;
    bool loaded = false;
    bool unavailable = false;
    for (const auto &sub : table.subObjects) {
        if (cancel && cancel->load())
            return;
        if (!sub.selected || sub.kind != MigrationObjectKind::Index || sub.objectKey.isEmpty())
            continue;
        auto &audit = out.semanticChecks[sub.objectKey];
        audit = sub.semanticAudit;
        if (!sub.manuallyEdited && (sub.disposition == ConversionDisposition::Skippable ||
                                    sub.disposition == ConversionDisposition::Degradable)) {
            audit.check = SemanticCheck::Skipped;
            continue;
        }
        if (!sub.expectedIndex || sub.activeTargetDdl().trimmed().isEmpty())
            continue;
        const QString name = sub.targetName.isEmpty() ? sub.name : sub.targetName;
        if (!loaded && !unavailable && tableExists) {
            try {
                readTableDetails(db, target, catalog, cancel);
                loaded = catalog.detailsLoaded;
                unavailable = !loaded;
            } catch (const std::exception &) {
                unavailable = true;
            }
        }
        if (cancel && cancel->load())
            return;
        const auto found = std::find_if(catalog.objects.cbegin(), catalog.objects.cend(), [&](const auto &o) {
            return o.kind == TableObjectKind::Index && o.name.compare(name, cs) == 0;
        });
        if (!loaded) {
            audit.check = SemanticCheck::Inconclusive;
            audit.detail = QStringLiteral("未取得目标表的索引目录");
        } else if (found == catalog.objects.cend()) {
            audit.check = sub.manuallyEdited ? SemanticCheck::Inconclusive : SemanticCheck::Mismatch;
            audit.detail = quesail::trText(QStringLiteral("目标表目录中未找到计划索引 %1")).arg(name);
        } else {
            auto expected = *sub.expectedIndex;
            // The accepted fallback changes the expected physical method, never the source risk list.
            if (sub.manuallyEdited && !sub.degradedDdl.isEmpty() &&
                sub.editedDdl.trimmed() == sub.degradedDdl.trimmed()) {
                expected.storageKind = IndexStorageType::BTree;
                expected.clustered = false;
                expected.includeColumns.clear();
            }
            compareIndexSemantics(audit, expected, parseIndexToIr(*found, target.driver), cs);
        }
        if (audit.check == SemanticCheck::Mismatch || audit.check == SemanticCheck::Inconclusive)
            out.warnings << quesail::trText(QStringLiteral("索引 %1.%2：%3")).arg(node.object, name, audit.detail);
    }
}

PostMigrationVerification runPostMigrationVerification(const ConnectionProfile &source,
                                                       const ConnectionProfile &target,
                                                       const MigrationTaskPlan &plan,
                                                       int sampleRows,
                                                       const Cancellation &cancel) {
    PostMigrationVerification out;
    if (cancel && cancel->load())
        return out;

    const ConnectionProfile scopedDst = scopedProfileForSchema(target, plan.targetSchema);
    auto dstDb = connectDatabase(scopedDst);
    QHash<QString, std::shared_ptr<Database>> srcDbBySchema;
    auto getSrcDb = [&](const QString &schema) -> Database & {
        const QString eff = effectiveSchemaName(source, schema);
        auto it = srcDbBySchema.find(eff);
        if (it != srcDbBySchema.end())
            return *it.value();
        std::shared_ptr<Database> db(connectDatabase(scopedProfileForSchema(source, eff)).release());
        auto *ptr = db.get();
        srcDbBySchema.insert(eff, std::move(db));
        return *ptr;
    };

    QMap<MigrationObjectKind, QPair<int, int>> counts;
    const int boundedSample = qBound(0, sampleRows, 200);
    const Qt::CaseSensitivity matchCs = plan.caseSensitiveMatching ? Qt::CaseSensitive : Qt::CaseInsensitive;

    for (const auto &obj : plan.objects) {
        if (!obj.selected)
            continue;
        if (cancel && cancel->load())
            break;

        const QString tgtName = obj.targetName.trimmed().isEmpty() ? obj.name : obj.targetName.trimmed();
        auto &pair = counts[obj.kind];
        ++pair.first;

        const bool exists = targetObjectExists(
            *dstDb, scopedDst, obj.kind, plan.targetSchema, tgtName, cancel, plan.caseSensitiveMatching);
        if (exists)
            ++pair.second;

        if (obj.kind == MigrationObjectKind::Table) {
            TableRowCountCheck rcc;
            rcc.schema = obj.schema;
            rcc.tableName = tgtName;

            const QString effSrcSchema = effectiveSchemaName(source, obj.schema);
            const ConnectionProfile scopedSrc = scopedProfileForSchema(source, effSrcSchema);
            Database &srcDb = getSrcDb(obj.schema);

            CatalogNode srcNode = obj.tablePlan.sourceTable;
            if (srcNode.object.isEmpty()) {
                srcNode.kind = QStringLiteral("table");
                srcNode.object = srcNode.name = obj.name;
                srcNode.schema = effSrcSchema;
                srcNode.database = scopedSrc.database;
            }
            CatalogNode dstNode = obj.tablePlan.targetTable;
            if (dstNode.object.isEmpty()) {
                dstNode.kind = QStringLiteral("table");
                dstNode.object = dstNode.name = tgtName;
                if (isMySqlFamily(target.driver))
                    dstNode.database = effectiveSchemaName(target, plan.targetSchema);
                else
                    dstNode.schema = effectiveSchemaName(target, plan.targetSchema);
            } else {
                dstNode.object = dstNode.name = tgtName;
            }

            verifyPlannedIndexes(*dstDb, scopedDst, dstNode, obj, exists, matchCs, cancel, out);

            try {
                rcc.sourceRows = queryTableRowCountSafe(srcDb, scopedSrc, srcNode, obj.whereFilter, cancel);
            } catch (const std::exception &) {
                rcc.sourceRows = obj.rowCount;
            }
            if (exists) {
                try {
                    rcc.targetRows = queryTableRowCountSafe(*dstDb, scopedDst, dstNode, {}, cancel);
                } catch (const std::exception &) {
                    rcc.targetRows = 0;
                }
            }
            rcc.matched = exists && (rcc.sourceRows == rcc.targetRows);
            if (!rcc.matched) {
                out.warnings << quesail::trText(QStringLiteral("表 %1 行数校验不一致（源 %2，目标 %3）"))
                                    .arg(tgtName)
                                    .arg(rcc.sourceRows)
                                    .arg(rcc.targetRows);
            }
            out.rowCounts.push_back(std::move(rcc));

            // Sampled PK data verification
            if (boundedSample > 0 && exists && obj.hasPrimaryKey && !obj.primaryKeyColumns.isEmpty() &&
                !obj.tablePlan.targetDefinition.columns.isEmpty()) {
                constexpr int kMaxSampleDiffDetailsPerTable = 200;
                constexpr int kMaxSampleDiffValueChars = 2048;
                auto clipSampleVal = [](const QVariant &v) -> QString {
                    if (!v.isValid() || v.isNull())
                        return QStringLiteral("<NULL>");
                    const QString raw = v.userType() == QMetaType::QByteArray
                                            ? QStringLiteral("0x") + QString::fromLatin1(v.toByteArray().toHex())
                                            : v.toString();
                    if (raw.size() <= kMaxSampleDiffValueChars)
                        return raw;
                    return raw.left(kMaxSampleDiffValueChars) +
                           quesail::trText(QStringLiteral("...(已截断，原始长度 %1 字符)")).arg(raw.size());
                };

                SampledDataDiff diff;
                diff.schema = obj.schema;
                diff.tableName = tgtName;
                diff.sourceTableName = obj.name;
                diff.targetSchema = !dstNode.schema.trimmed().isEmpty()
                                        ? dstNode.schema
                                        : effectiveSchemaName(target, plan.targetSchema);

                const ResolvedTransferColumns resolvedCols = resolveTransferColumns(
                    obj, obj.tablePlan.targetDefinition, source.driver, target.driver, plan.caseSensitiveMatching);
                const QStringList &srcCols = resolvedCols.srcQuotedCols;
                const QStringList &dstCols = resolvedCols.dstQuotedCols;
                const QStringList &srcPkCols = resolvedCols.srcPkQuoted;
                const QStringList &dstPkCols = resolvedCols.dstPkQuoted;
                const QVector<int> &pkPositions = resolvedCols.pkColIndices;

                diff.columnTypes.reserve(srcCols.size());
                for (int c = 0; c < srcCols.size(); ++c) {
                    SampledColumnTypeInfo ct;
                    ct.columnIndex = c;
                    ct.sourceColumnName = resolvedCols.srcColNames.value(c);
                    ct.sourceColumnType = resolvedCols.srcColTypes.value(c);
                    ct.targetColumnName = resolvedCols.dstColNames.value(c);
                    ct.targetColumnType = resolvedCols.dstColTypes.value(c);
                    diff.columnTypes.push_back(std::move(ct));
                }

                if (!srcCols.isEmpty() && !srcPkCols.isEmpty()) {
                    QStringList whereParts;
                    if (!obj.whereFilter.trimmed().isEmpty())
                        whereParts.append(QStringLiteral("(") + obj.whereFilter.trimmed() + QStringLiteral(")"));
                    const QString sampleSql = buildFilteredPagedSelectSql(
                        scopedSrc, srcNode, srcCols, srcPkCols, whereParts, 0, boundedSample);
                    diff.sourceSampleSql = sampleSql;
                    try {
                        const QueryResult srcSample = srcDb.execute(
                            sampleSql, {boundedSample + 1, 8 * 1024 * 1024, 1048576}, cancel);
                        if (srcSample.error.isEmpty()) {
                            for (const auto &sRow : srcSample.rows) {
                                if (cancel && cancel->load())
                                    break;
                                ++diff.sampledRows;
                                QStringList srcConds;
                                QStringList dstConds;
                                for (int i = 0; i < pkPositions.size(); ++i) {
                                    const QVariant pkVal = sRow.value(pkPositions[i]);
                                    srcConds.append(QStringLiteral("%1 = %2")
                                                        .arg(srcPkCols[i], formatSqlLiteralValue(pkVal, source.driver)));
                                    dstConds.append(QStringLiteral("%1 = %2")
                                                        .arg(dstPkCols[i], formatSqlLiteralValue(pkVal, target.driver)));
                                }
                                const QString pkSummary = dstConds.join(QStringLiteral(", "));
                                const QString sourceLookupSql = QStringLiteral("SELECT %1 FROM %2 WHERE %3")
                                                                    .arg(srcCols.join(QStringLiteral(", ")),
                                                                         tableQualifiedName(scopedSrc, srcNode),
                                                                         srcConds.join(QStringLiteral(" AND ")));
                                const QString lookupSql = QStringLiteral("SELECT %1 FROM %2 WHERE %3")
                                                              .arg(dstCols.join(QStringLiteral(", ")),
                                                                   tableQualifiedName(scopedDst, dstNode),
                                                                   dstConds.join(QStringLiteral(" AND ")));
                                const QueryResult dstRowRes = dstDb->execute(lookupSql, {2, 1024 * 1024, 1048576}, cancel);
                                if (!dstRowRes.error.isEmpty() || dstRowRes.rows.isEmpty()) {
                                    ++diff.mismatchedRows;
                                    const QString reason = !dstRowRes.error.isEmpty()
                                                               ? QStringLiteral("target_query_error")
                                                               : QStringLiteral("missing_in_target");
                                    if (diff.details.size() < kMaxSampleDiffDetailsPerTable) {
                                        SampledDiffDetail detail;
                                        detail.pkCondition = pkSummary;
                                        detail.columnIndex = -1;
                                        detail.reason = reason;
                                        detail.targetValue = dstRowRes.error.trimmed().left(kMaxSampleDiffValueChars);
                                        detail.sourceLookupSql = sourceLookupSql;
                                        detail.targetLookupSql = lookupSql;
                                        diff.details.push_back(std::move(detail));
                                    }
                                    if (diff.mismatchExamples.size() < 5) {
                                        diff.mismatchExamples.append(
                                            !dstRowRes.error.isEmpty()
                                                ? quesail::trText(QStringLiteral("目标查询失败(%1)：%2")).arg(pkSummary, dstRowRes.error.left(80))
                                                : quesail::trText(QStringLiteral("目标缺失主键行：%1")).arg(pkSummary));
                                    }
                                    continue;
                                }
                                const auto &dRow = dstRowRes.rows.front();
                                bool rowMatch = true;
                                for (int c = 0; c < srcCols.size(); ++c) {
                                    if (!compareNormalizedVariants(sRow.value(c), dRow.value(c))) {
                                        rowMatch = false;
                                        const QString srcColName = resolvedCols.srcColNames.value(c);
                                        const QString srcColType = resolvedCols.srcColTypes.value(c);
                                        const QString dstColName = resolvedCols.dstColNames.value(c);
                                        const QString dstColType = resolvedCols.dstColTypes.value(c);
                                        const QString srcValStr = clipSampleVal(sRow.value(c));
                                        const QString dstValStr = clipSampleVal(dRow.value(c));
                                        if (diff.details.size() < kMaxSampleDiffDetailsPerTable) {
                                            SampledDiffDetail detail;
                                            detail.pkCondition = pkSummary;
                                            detail.columnIndex = c;
                                            detail.sourceColumnName = srcColName;
                                            detail.sourceColumnType = srcColType;
                                            detail.targetColumnName = dstColName;
                                            detail.targetColumnType = dstColType;
                                            detail.sourceValue = srcValStr;
                                            detail.targetValue = dstValStr;
                                            detail.reason = QStringLiteral("value_mismatch");
                                            detail.sourceLookupSql = sourceLookupSql;
                                            detail.targetLookupSql = lookupSql;
                                            diff.details.push_back(std::move(detail));
                                        }
                                        if (diff.mismatchExamples.size() < 5) {
                                            const QString colDesc = !srcColName.isEmpty()
                                                                        ? QStringLiteral("%1(%2 -> %3)")
                                                                              .arg(srcColName,
                                                                                   srcColType.isEmpty() ? QStringLiteral("未知") : srcColType,
                                                                                   dstColType.isEmpty() ? QStringLiteral("未知") : dstColType)
                                                                        : QStringLiteral("#%1").arg(c);
                                            diff.mismatchExamples.append(
                                                quesail::trText(QStringLiteral("行(%1) 字段 %2 不一致：源=%3, 目标=%4"))
                                                    .arg(pkSummary, colDesc, srcValStr.left(64), dstValStr.left(64)));
                                        }
                                    }
                                }
                                if (!rowMatch)
                                    ++diff.mismatchedRows;
                            }
                        }
                    } catch (const std::exception &) {
                    }
                }
                out.sampledDiffs.push_back(std::move(diff));
            }

            // Foreign key integrity check on target
            QVector<TableObject> expectedFks;
            for (const auto &tobj : obj.tablePlan.targetDefinition.objects) {
                if (tobj.kind == TableObjectKind::ForeignKey)
                    expectedFks.push_back(tobj);
            }
            if (!expectedFks.isEmpty()) {
                QVector<QPair<QString, QString>> foundFks; // (constraintName, referenceTable)
                if (exists) {
                    const K tk = target.driver;
                    const QString effTargetSchema = effectiveSchemaName(target, plan.targetSchema);
                    try {
                        QString fkQuery;
                        if (isSqliteFamily(tk)) {
                            fkQuery = QStringLiteral("PRAGMA %1.foreign_key_list(%2)")
                                          .arg(quoteIdentifier(effTargetSchema, tk),
                                               quoteIdentifier(tgtName, tk));
                        } else if (isMySqlFamily(tk)) {
                            const QString schExpr = plan.caseSensitiveMatching
                                                        ? QStringLiteral("tc.TABLE_SCHEMA = %1")
                                                        : QStringLiteral("LOWER(tc.TABLE_SCHEMA) = LOWER(%1)");
                            const QString tblExpr = plan.caseSensitiveMatching
                                                        ? QStringLiteral("tc.TABLE_NAME = %2")
                                                        : QStringLiteral("LOWER(tc.TABLE_NAME) = LOWER(%2)");
                            fkQuery = QStringLiteral(
                                "SELECT tc.CONSTRAINT_NAME, COALESCE(kcu.REFERENCED_TABLE_NAME, ''), tc.TABLE_NAME "
                                "FROM information_schema.TABLE_CONSTRAINTS tc "
                                "LEFT JOIN information_schema.KEY_COLUMN_USAGE kcu "
                                "ON kcu.CONSTRAINT_SCHEMA = tc.CONSTRAINT_SCHEMA "
                                "AND kcu.TABLE_NAME = tc.TABLE_NAME "
                                "AND kcu.CONSTRAINT_NAME = tc.CONSTRAINT_NAME "
                                "WHERE tc.CONSTRAINT_TYPE = 'FOREIGN KEY' "
                                "AND %1 AND %2")
                                          .arg(schExpr.arg(sqlStringLiteral(effTargetSchema, tk)),
                                               tblExpr.arg(sqlStringLiteral(tgtName, tk)));
                        } else if (isPostgresFamily(tk)) {
                            const QString schExpr = plan.caseSensitiveMatching
                                                        ? QStringLiteral("nsp.nspname = %1")
                                                        : QStringLiteral("LOWER(nsp.nspname) = LOWER(%1)");
                            const QString tblExpr = plan.caseSensitiveMatching
                                                        ? QStringLiteral("rel.relname = %2")
                                                        : QStringLiteral("LOWER(rel.relname) = LOWER(%2)");
                            fkQuery = QStringLiteral(
                                "SELECT con.conname, COALESCE(ref.relname, ''), rel.relname "
                                "FROM pg_catalog.pg_constraint con "
                                "JOIN pg_catalog.pg_class rel ON rel.oid = con.conrelid "
                                "JOIN pg_catalog.pg_namespace nsp ON nsp.oid = rel.relnamespace "
                                "LEFT JOIN pg_catalog.pg_class ref ON ref.oid = con.confrelid "
                                "WHERE con.contype = 'f' AND %1 AND %2")
                                          .arg(schExpr.arg(sqlStringLiteral(effTargetSchema, tk)),
                                               tblExpr.arg(sqlStringLiteral(tgtName, tk)));
                        } else if (isOracleFamily(tk) || tk == K::Dameng) {
                            const QString schLit = sqlStringLiteral(
                                plan.caseSensitiveMatching ? effTargetSchema : effTargetSchema.toUpper(), tk);
                            const QString tblLit = sqlStringLiteral(
                                plan.caseSensitiveMatching ? tgtName : tgtName.toUpper(), tk);
                            fkQuery = QStringLiteral(
                                "SELECT c.constraint_name, COALESCE(r.table_name, ''), c.table_name "
                                "FROM all_constraints c "
                                "LEFT JOIN all_constraints r ON r.owner = c.r_owner AND r.constraint_name = c.r_constraint_name "
                                "WHERE c.constraint_type = 'R' AND %1 AND %2")
                                          .arg(plan.caseSensitiveMatching
                                                   ? QStringLiteral("c.owner = %1").arg(schLit)
                                                   : QStringLiteral("UPPER(c.owner) = UPPER(%1)").arg(schLit),
                                               plan.caseSensitiveMatching
                                                   ? QStringLiteral("c.table_name = %1").arg(tblLit)
                                                   : QStringLiteral("UPPER(c.table_name) = UPPER(%1)").arg(tblLit));
                        } else if (tk == K::SQLServer) {
                            const QString schExpr = plan.caseSensitiveMatching
                                                        ? QStringLiteral("s.name = %1")
                                                        : QStringLiteral("LOWER(s.name) = LOWER(%1)");
                            const QString tblExpr = plan.caseSensitiveMatching
                                                        ? QStringLiteral("t.name = %2")
                                                        : QStringLiteral("LOWER(t.name) = LOWER(%2)");
                            fkQuery = QStringLiteral(
                                "SELECT fk.name, COALESCE(rt.name, ''), t.name "
                                "FROM sys.foreign_keys fk "
                                "JOIN sys.tables t ON t.object_id = fk.parent_object_id "
                                "JOIN sys.schemas s ON s.schema_id = t.schema_id "
                                "LEFT JOIN sys.tables rt ON rt.object_id = fk.referenced_object_id "
                                "WHERE %1 AND %2")
                                          .arg(schExpr.arg(sqlStringLiteral(effTargetSchema, tk)),
                                               tblExpr.arg(sqlStringLiteral(tgtName, tk)));
                        } else if (tk == K::Db2) {
                            const QString schLit = sqlStringLiteral(
                                plan.caseSensitiveMatching ? effTargetSchema : effTargetSchema.toUpper(), tk);
                            const QString tblLit = sqlStringLiteral(
                                plan.caseSensitiveMatching ? tgtName : tgtName.toUpper(), tk);
                            fkQuery = QStringLiteral(
                                "SELECT tc.CONSTNAME, COALESCE(rc.REFTABNAME, ''), tc.TABNAME "
                                "FROM SYSCAT.TABCONST tc "
                                "LEFT JOIN SYSCAT.REFERENCES rc ON rc.TABSCHEMA = tc.TABSCHEMA "
                                "AND rc.TABNAME = tc.TABNAME AND rc.CONSTNAME = tc.CONSTNAME "
                                "WHERE tc.TYPE = 'F' AND %1 AND %2")
                                          .arg(plan.caseSensitiveMatching
                                                   ? QStringLiteral("tc.TABSCHEMA = %1").arg(schLit)
                                                   : QStringLiteral("UPPER(tc.TABSCHEMA) = UPPER(%1)").arg(schLit),
                                               plan.caseSensitiveMatching
                                                   ? QStringLiteral("tc.TABNAME = %1").arg(tblLit)
                                                   : QStringLiteral("UPPER(tc.TABNAME) = UPPER(%1)").arg(tblLit));
                        }

                        if (!fkQuery.isEmpty()) {
                            const QueryResult fkRes = dstDb->execute(fkQuery, {1024, 4 * 1024 * 1024, 65536}, cancel);
                            if (fkRes.error.isEmpty()) {
                                for (const auto &row : fkRes.rows) {
                                    if (isSqliteFamily(tk)) {
                                        foundFks.append({QString{}, row.value(2).toString()});
                                    } else {
                                        const QString rowTbl = row.value(2).toString();
                                        if (!rowTbl.isEmpty() && rowTbl.compare(tgtName, matchCs) != 0)
                                            continue;
                                        foundFks.append({row.value(0).toString(), row.value(1).toString()});
                                    }
                                }
                            }
                        }
                    } catch (const std::exception &) {
                    }
                }

                for (const auto &expFk : expectedFks) {
                    ForeignKeyIntegrityCheck fkc;
                    fkc.schema = obj.schema;
                    fkc.tableName = tgtName;
                    fkc.constraintName = expFk.name;
                    fkc.referenceTable = expFk.referenceTable;

                    bool matched = false;
                    for (const auto &found : foundFks) {
                        if (!expFk.name.isEmpty() && !found.first.isEmpty() &&
                            found.first.compare(expFk.name, matchCs) == 0) {
                            matched = true;
                            break;
                        }
                        if (!expFk.referenceTable.isEmpty() &&
                            found.second.compare(expFk.referenceTable, matchCs) == 0) {
                            matched = true;
                            break;
                        }
                    }
                    fkc.existsInTarget = exists && matched;
                    fkc.detail = fkc.existsInTarget
                                     ? QStringLiteral("目标外键约束已存在")
                                     : quesail::trText(QStringLiteral("目标库缺少外键约束（引用 %1）")).arg(expFk.referenceTable);
                    if (!fkc.existsInTarget) {
                        out.warnings << quesail::trText(QStringLiteral("表 %1 外键 %2（引用 %3）在目标库未就绪"))
                                            .arg(tgtName,
                                                 expFk.name.isEmpty() ? QStringLiteral("<unnamed>") : expFk.name,
                                                 expFk.referenceTable);
                    }
                    out.foreignKeyChecks.push_back(std::move(fkc));
                }
            }
        } else if (obj.kind == MigrationObjectKind::View ||
                   obj.kind == MigrationObjectKind::MaterializedView ||
                   obj.kind == MigrationObjectKind::Function ||
                   obj.kind == MigrationObjectKind::Procedure ||
                   obj.kind == MigrationObjectKind::Trigger ||
                   obj.kind == MigrationObjectKind::Package) {
            RoutineCompileCheck rcc;
            rcc.schema = obj.schema;
            rcc.objectName = tgtName;
            rcc.kind = obj.kind;
            rcc.valid = exists;
            rcc.statusText = exists ? QStringLiteral("已存在") : QStringLiteral("缺失");
            const bool isView = obj.kind == MigrationObjectKind::View || obj.kind == MigrationObjectKind::MaterializedView;
            SemanticAudit viewAudit;
            if (isView) {
                viewAudit = assessViewSemantics(obj.sourceDdl, source.driver, target.driver);
                viewAudit.check = exists ? SemanticCheck::Inconclusive : SemanticCheck::Mismatch;
                viewAudit.detail = exists ? QStringLiteral("无法读取目标视图输出列") : QStringLiteral("未找到目标视图");
            }

            if (exists) {
                const K tk = target.driver;
                const QString effTargetSchema = effectiveSchemaName(target, plan.targetSchema);
                try {
                    if (obj.kind == MigrationObjectKind::View || obj.kind == MigrationObjectKind::MaterializedView) {
                        CatalogNode vNode;
                        vNode.kind = migrationObjectKindKey(obj.kind);
                        vNode.object = vNode.name = tgtName;
                        if (isMySqlFamily(tk))
                            vNode.database = effTargetSchema;
                        else
                            vNode.schema = effTargetSchema;
                        const QueryResult vr = dstDb->execute(
                            QStringLiteral("SELECT * FROM ") + tableQualifiedName(scopedDst, vNode) + QStringLiteral(" WHERE 1=0"),
                            {1, 4096, 256}, cancel);
                        if (!vr.error.isEmpty()) {
                            rcc.valid = false;
                            rcc.statusText = quesail::trText(QStringLiteral("视图失效：%1")).arg(vr.error);
                        } else {
                            rcc.statusText = QStringLiteral("VALID");
                            // A valid target view can still expose different columns. Never read its data here.
                            viewAudit.detail = QStringLiteral("无法读取源视图输出列");
                            if (!vr.cancelled && !(cancel && cancel->load())) {
                                try {
                                    const auto schema = effectiveSchemaName(source, obj.schema);
                                    const auto scopedSrc = scopedProfileForSchema(source, schema);
                                    CatalogNode srcView;
                                    srcView.kind = vNode.kind;
                                    srcView.object = srcView.name = obj.name;
                                    if (isMySqlFamily(source.driver))
                                        srcView.database = schema;
                                    else
                                        srcView.schema = schema;
                                    const auto sr = getSrcDb(schema).execute(
                                        QStringLiteral("SELECT * FROM ") + tableQualifiedName(scopedSrc, srcView) +
                                        QStringLiteral(" WHERE 1=0"), {1, 4096, 256}, cancel);
                                    if (sr.error.isEmpty() && !sr.cancelled && !sr.truncated && !vr.truncated)
                                        compareViewColumns(viewAudit, sr.columns, vr.columns, matchCs);
                                } catch (const std::exception &) {
                                    // A source permission failure must not mark the target view invalid.
                                }
                            }
                        }
                    } else if (isOracleFamily(tk) || tk == K::Dameng) {
                        const QString schLit = sqlStringLiteral(
                            plan.caseSensitiveMatching ? effTargetSchema : effTargetSchema.toUpper(), tk);
                        const QString objLit = sqlStringLiteral(
                            plan.caseSensitiveMatching ? tgtName : tgtName.toUpper(), tk);
                        const QString statusSql = plan.caseSensitiveMatching
                                                      ? QStringLiteral("SELECT status FROM all_objects WHERE owner=%1 AND object_name=%2").arg(schLit, objLit)
                                                      : QStringLiteral("SELECT status FROM all_objects WHERE UPPER(owner)=UPPER(%1) AND UPPER(object_name)=UPPER(%2)").arg(schLit, objLit);
                        const QueryResult sr = dstDb->execute(statusSql, {2, 4096, 256}, cancel);
                        if (sr.error.isEmpty() && !sr.rows.isEmpty()) {
                            const QString st = sr.rows.front().value(0).toString().toUpper();
                            rcc.valid = (st == QLatin1String("VALID"));
                            rcc.statusText = st;
                        }
                    } else if (isSqliteFamily(tk)) {
                        rcc.statusText = QStringLiteral("VALID");
                    } else {
                        rcc.statusText = QStringLiteral("VALID");
                    }
                } catch (const std::exception &e) {
                    rcc.valid = false;
                    rcc.statusText = QString::fromUtf8(e.what());
                }
            }
            if (!rcc.valid) {
                out.warnings << quesail::trText(QStringLiteral("%1 %2 编译或校验未通过：%3"))
                                    .arg(migrationObjectKindLabel(obj.kind), tgtName, rcc.statusText);
            }
            if (isView) {
                out.semanticChecks.insert(obj.objectKey, viewAudit);
                if (viewAudit.check != SemanticCheck::Matched)
                    out.warnings << quesail::trText(QStringLiteral("视图 %1：%2")).arg(tgtName, viewAudit.detail);
            }
            out.routineChecks.push_back(std::move(rcc));
        }
    }

    for (auto it = counts.cbegin(); it != counts.cend(); ++it) {
        ObjectCountCheck occ;
        occ.kind = it.key();
        occ.sourceCount = it.value().first;
        occ.targetCount = it.value().second;
        out.objectCounts.push_back(std::move(occ));
    }

    return out;
}

QString exportSampledDataDiffReport(const MigrationTaskPlan &plan,
                                    const QVector<SampledDataDiff> &diffs,
                                    int filterDiffIndex,
                                    const FailedObjectExportContext &context) {
    if (diffs.isEmpty())
        return {};

    QVector<int> selectedIndices;
    if (filterDiffIndex >= 0 && filterDiffIndex < diffs.size()) {
        selectedIndices.push_back(filterDiffIndex);
    } else {
        for (int i = 0; i < diffs.size(); ++i) {
            const auto &d = diffs[i];
            if (d.mismatchedRows > 0 || !d.details.isEmpty() || !d.mismatchExamples.isEmpty())
                selectedIndices.push_back(i);
        }
        if (selectedIndices.isEmpty()) {
            for (int i = 0; i < diffs.size(); ++i)
                selectedIndices.push_back(i);
        }
    }

    const QString srcDesc = formatDbTypeAndVersion(context.sourceDriver, context.sourceVersion);
    const QString dstDesc = formatDbTypeAndVersion(context.targetDriver, context.targetVersion);

    QStringList sections;
    {
        QStringList header;
        header << QStringLiteral("======================================================================");
        header << QStringLiteral("Quesail 跨库迁移抽样数据比对差异诊断报告");
        header << quesail::trText(QStringLiteral("导出范围: %1（共 %2 张表）"))
                      .arg(filterDiffIndex >= 0 ? QStringLiteral("单表详情") : QStringLiteral("批量差异导出"))
                      .arg(selectedIndices.size());
        if (!plan.taskId.trimmed().isEmpty())
            header << quesail::trText(QStringLiteral("任务 ID: %1")).arg(plan.taskId);
        header << quesail::trText(QStringLiteral("导出时间 (UTC): %1")).arg(QDateTime::currentDateTimeUtc().toString(Qt::ISODate));
        header << quesail::trText(QStringLiteral("源库类型与版本: %1")).arg(srcDesc);
        header << quesail::trText(QStringLiteral("目标库类型与版本: %1")).arg(dstDesc);
        header << QStringLiteral("======================================================================");
        sections.append(header.join(QLatin1Char('\n')));
    }

    auto findFallbackColumnTypes = [&](const SampledDataDiff &d) -> QVector<SampledColumnTypeInfo> {
        QVector<SampledColumnTypeInfo> cols;
        for (const auto &obj : plan.objects) {
            if (obj.kind != MigrationObjectKind::Table)
                continue;
            const bool schemaMatch = d.schema.isEmpty() || obj.schema.isEmpty() ||
                                     obj.schema.compare(d.schema, Qt::CaseInsensitive) == 0;
            if (!schemaMatch)
                continue;
            const bool nameMatch =
                (!d.sourceTableName.isEmpty() && obj.name.compare(d.sourceTableName, Qt::CaseInsensitive) == 0) ||
                obj.targetName.compare(d.tableName, Qt::CaseInsensitive) == 0 ||
                obj.name.compare(d.tableName, Qt::CaseInsensitive) == 0;
            if (!nameMatch)
                continue;
            const auto &maps = obj.tablePlan.columnMappings;
            for (int i = 0; i < maps.size(); ++i) {
                SampledColumnTypeInfo info;
                info.columnIndex = i;
                info.sourceColumnName = maps[i].columnName;
                info.sourceColumnType = maps[i].sourceType;
                info.targetColumnName = maps[i].effectiveTargetColumnName();
                info.targetColumnType = maps[i].targetType;
                cols.push_back(std::move(info));
            }
            if (!cols.isEmpty())
                break;
        }
        return cols;
    };

    for (int pos = 0; pos < selectedIndices.size(); ++pos) {
        const auto &d = diffs[selectedIndices[pos]];
        const QString srcTbl = d.sourceTableName.trimmed().isEmpty() ? d.tableName : d.sourceTableName;
        const QString dstSch = !d.targetSchema.trimmed().isEmpty()
                                   ? d.targetSchema
                                   : (plan.targetSchema.trimmed().isEmpty() ? d.schema : plan.targetSchema);
        const QString fullSrc = d.schema.isEmpty() ? srcTbl : QStringLiteral("%1.%2").arg(d.schema, srcTbl);
        const QString fullDst = dstSch.isEmpty() ? d.tableName : QStringLiteral("%1.%2").arg(dstSch, d.tableName);

        QStringList b;
        b << QStringLiteral("----------------------------------------------------------------------");
        b << quesail::trText(QStringLiteral("表 #%1: 源表 %2 -> 目标表 %3")).arg(pos + 1).arg(fullSrc, fullDst);
        b << quesail::trText(QStringLiteral("抽样行数: %1 | 不一致行数: %2 | 差异明细条数: %3"))
                 .arg(d.sampledRows)
                 .arg(d.mismatchedRows)
                 .arg(d.details.size());

        b << QString();
        b << QStringLiteral("[源库抽样查询方式 (SQL)]");
        b << (d.sourceSampleSql.trimmed().isEmpty() ? QStringLiteral("(未记录抽样 SQL)") : d.sourceSampleSql.trimmed());

        const QVector<SampledColumnTypeInfo> cols = d.columnTypes.isEmpty() ? findFallbackColumnTypes(d) : d.columnTypes;
        b << QString();
        b << QStringLiteral("[两端字段类型对照]");
        if (cols.isEmpty()) {
            b << QStringLiteral("(未采集到字段类型映射)");
        } else {
            for (const auto &c : cols) {
                b << quesail::trText(QStringLiteral("  #%1  源字段: %2 (%3)  ->  目标字段: %4 (%5)"))
                         .arg(c.columnIndex)
                         .arg(c.sourceColumnName.isEmpty() ? QStringLiteral("-") : c.sourceColumnName,
                              c.sourceColumnType.isEmpty() ? QStringLiteral("未知") : c.sourceColumnType,
                              c.targetColumnName.isEmpty() ? QStringLiteral("-") : c.targetColumnName,
                              c.targetColumnType.isEmpty() ? QStringLiteral("未知") : c.targetColumnType);
            }
        }

        b << QString();
        b << QStringLiteral("[差异数据明细]");
        if (!d.details.isEmpty()) {
            for (int k = 0; k < d.details.size(); ++k) {
                const auto &dt = d.details[k];
                QString reasonLabel = QStringLiteral("字段值不一致");
                if (dt.reason == QLatin1String("missing_in_target"))
                    reasonLabel = QStringLiteral("目标库缺失对应主键行");
                else if (dt.reason == QLatin1String("target_query_error"))
                    reasonLabel = QStringLiteral("目标库查询失败");

                b << quesail::trText(QStringLiteral("  [差异 #%1] 类型: %2 | 主键条件: %3"))
                         .arg(k + 1)
                         .arg(reasonLabel, dt.pkCondition);
                if (dt.columnIndex >= 0) {
                    b << quesail::trText(QStringLiteral("    差异字段与类型: #%1 源 %2 [%3]  ->  目标 %4 [%5]"))
                             .arg(dt.columnIndex)
                             .arg(dt.sourceColumnName.isEmpty() ? QStringLiteral("-") : dt.sourceColumnName,
                                  dt.sourceColumnType.isEmpty() ? QStringLiteral("未知") : dt.sourceColumnType,
                                  dt.targetColumnName.isEmpty() ? QStringLiteral("-") : dt.targetColumnName,
                                  dt.targetColumnType.isEmpty() ? QStringLiteral("未知") : dt.targetColumnType);
                    b << quesail::trText(QStringLiteral("    源库值: %1")).arg(dt.sourceValue);
                    b << quesail::trText(QStringLiteral("    目标库值: %1")).arg(dt.targetValue);
                } else if (!dt.targetValue.isEmpty()) {
                    b << quesail::trText(QStringLiteral("    目标库错误/返回: %1")).arg(dt.targetValue);
                }
                if (!dt.sourceLookupSql.trimmed().isEmpty())
                    b << quesail::trText(QStringLiteral("    源库核对查询 SQL: %1")).arg(dt.sourceLookupSql.trimmed());
                if (!dt.targetLookupSql.trimmed().isEmpty())
                    b << quesail::trText(QStringLiteral("    目标库核对查询 SQL: %1")).arg(dt.targetLookupSql.trimmed());
            }
        } else if (!d.mismatchExamples.isEmpty()) {
            for (int k = 0; k < d.mismatchExamples.size(); ++k)
                b << quesail::trText(QStringLiteral("  [差异 #%1] %2")).arg(k + 1).arg(d.mismatchExamples[k]);
        } else {
            b << QStringLiteral("  完全一致，未发现差异数据。");
        }

        sections.append(b.join(QLatin1Char('\n')));
    }

    return sections.join(QStringLiteral("\n\n")) + QLatin1Char('\n');
}

MigrationReportAnalysis analyzeMigrationReport(const MigrationTaskReport &report) {
    MigrationReportAnalysis out;
    out.totalItems = report.objects.size();
    out.migratedRows = report.totalMigratedRows;
    out.failedRows = report.totalFailedRows;
    out.totalElapsedMs = qMax<qint64>(0, report.elapsedMs);
    out.sourceTotalBytes = qMax<qint64>(0, report.sourceTotalBytes);
    out.targetTotalBytes = qMax<qint64>(0, report.targetTotalBytes);
    if (out.sourceTotalBytes > 0 && out.targetTotalBytes > 0)
        out.storageRatio = static_cast<double>(out.targetTotalBytes) / static_cast<double>(out.sourceTotalBytes);

    QHash<int, MigrationObjectKindStat> kindMap;
    qint64 fallbackIndexMs = 0;
    qint64 fallbackConstraintMs = 0;
    qint64 fallbackFkMs = 0;
    qint64 fallbackSchemaMs = 0;
    qint64 fallbackDataMs = 0;

    for (const auto &obj : report.objects) {
        const bool isData = (obj.kind == MigrationObjectKind::TableData);
        if (isData) {
            ++out.dataTableCount;
            fallbackDataMs += qMax<qint64>(0, obj.elapsedMs);
        } else {
            ++out.schemaObjectCount;
            if (obj.schemaApplied || obj.status == QLatin1String("success") ||
                obj.status == QLatin1String("warning") || obj.status == QLatin1String("resolved")) {
                ++out.createdObjectCount;
            }
            if (obj.kind == MigrationObjectKind::Index)
                fallbackIndexMs += qMax<qint64>(0, obj.elapsedMs);
            else if (obj.kind == MigrationObjectKind::Constraint)
                fallbackConstraintMs += qMax<qint64>(0, obj.elapsedMs);
            else if (obj.kind == MigrationObjectKind::ForeignKey)
                fallbackFkMs += qMax<qint64>(0, obj.elapsedMs);
            else
                fallbackSchemaMs += qMax<qint64>(0, obj.elapsedMs);
        }

        auto &ks = kindMap[static_cast<int>(obj.kind)];
        ks.kind = obj.kind;
        ++ks.total;
        ks.totalElapsedMs += qMax<qint64>(0, obj.elapsedMs);

        if (obj.status == QLatin1String("success")) {
            ++out.successCount;
            ++ks.success;
        } else if (obj.status == QLatin1String("warning")) {
            ++out.warningCount;
            ++ks.warning;
        } else if (obj.status == QLatin1String("failed")) {
            ++out.failedCount;
            ++ks.failed;
        } else if (obj.status == QLatin1String("skipped")) {
            ++out.skippedCount;
            ++ks.skipped;
        } else if (obj.status == QLatin1String("resolved")) {
            ++out.resolvedCount;
            ++ks.resolved;
        }
    }

    for (const auto &err : report.errors) {
        if (!err.resolvedManually)
            ++out.unresolvedErrorCount;
    }

    const int attemptedObjects = qMax(0, out.totalItems - out.skippedCount);
    const int effectiveGood = out.successCount + out.warningCount + out.resolvedCount;
    if (attemptedObjects > 0)
        out.objectSuccessRatePercent = qBound(0.0, (100.0 * static_cast<double>(effectiveGood)) / attemptedObjects, 100.0);
    else
        out.objectSuccessRatePercent = (out.unresolvedErrorCount == 0 && !report.cancelled) ? 100.0 : 0.0;

    out.schemaElapsedMs = report.stepElapsedMs.contains(QStringLiteral("S4"))
                              ? report.stepElapsedMs.value(QStringLiteral("S4"))
                              : fallbackSchemaMs;
    out.dataElapsedMs = report.stepElapsedMs.contains(QStringLiteral("S5"))
                            ? report.stepElapsedMs.value(QStringLiteral("S5"))
                            : fallbackDataMs;
    out.indexElapsedMs = report.stepElapsedMs.contains(QStringLiteral("S6_INDEX"))
                             ? report.stepElapsedMs.value(QStringLiteral("S6_INDEX"))
                             : fallbackIndexMs;
    out.constraintElapsedMs = report.stepElapsedMs.contains(QStringLiteral("S6_CONSTRAINT"))
                                  ? report.stepElapsedMs.value(QStringLiteral("S6_CONSTRAINT"))
                                  : fallbackConstraintMs;
    out.foreignKeyElapsedMs = report.stepElapsedMs.contains(QStringLiteral("S6_FK"))
                                  ? report.stepElapsedMs.value(QStringLiteral("S6_FK"))
                                  : fallbackFkMs;
    const qint64 subSum = out.indexElapsedMs + out.constraintElapsedMs + out.foreignKeyElapsedMs;
    out.postConstraintsElapsedMs = report.stepElapsedMs.contains(QStringLiteral("S6"))
                                       ? report.stepElapsedMs.value(QStringLiteral("S6"))
                                       : subSum;
    out.verifyElapsedMs = report.stepElapsedMs.value(QStringLiteral("S7"), 0);

    const qint64 rateBasisMs = out.dataElapsedMs > 0 ? out.dataElapsedMs : out.totalElapsedMs;
    if (out.migratedRows > 0 && rateBasisMs > 0)
        out.throughputRowsPerSec = static_cast<double>(out.migratedRows) * 1000.0 / static_cast<double>(rateBasisMs);

    const qint64 phaseSum = qMax<qint64>(
        1, out.schemaElapsedMs + out.dataElapsedMs + out.indexElapsedMs + out.constraintElapsedMs +
               out.foreignKeyElapsedMs + out.verifyElapsedMs);
    const qint64 shareDenom = qMax(out.totalElapsedMs, phaseSum);
    auto addPhase = [&](const QString &key, const QString &label, qint64 ms) {
        MigrationPhaseTimingStat pt;
        pt.key = key;
        pt.label = label;
        pt.elapsedMs = qMax<qint64>(0, ms);
        pt.sharePercent = shareDenom > 0 ? qBound(0.0, (100.0 * static_cast<double>(pt.elapsedMs)) / shareDenom, 100.0) : 0.0;
        out.phaseTimings.push_back(std::move(pt));
    };
    addPhase(QStringLiteral("S4"), QStringLiteral("对象结构创建 (S4)"), out.schemaElapsedMs);
    addPhase(QStringLiteral("S5"), QStringLiteral("表数据迁移 (S5)"), out.dataElapsedMs);
    addPhase(QStringLiteral("S6_INDEX"), QStringLiteral("加索引耗时 (S6)"), out.indexElapsedMs);
    addPhase(QStringLiteral("S6_CONSTRAINT"), QStringLiteral("加约束耗时 (S6)"), out.constraintElapsedMs);
    addPhase(QStringLiteral("S6_FK"), QStringLiteral("加外键耗时 (S6)"), out.foreignKeyElapsedMs);
    addPhase(QStringLiteral("S7"), QStringLiteral("迁移后校验 (S7)"), out.verifyElapsedMs);

    for (const auto kindVal : {MigrationObjectKind::Sequence, MigrationObjectKind::Type,
                               MigrationObjectKind::Table, MigrationObjectKind::TableData,
                               MigrationObjectKind::Index, MigrationObjectKind::Constraint,
                               MigrationObjectKind::ForeignKey, MigrationObjectKind::View,
                               MigrationObjectKind::MaterializedView, MigrationObjectKind::Function,
                               MigrationObjectKind::Procedure, MigrationObjectKind::Package,
                               MigrationObjectKind::Trigger, MigrationObjectKind::DbLink}) {
        const auto it = kindMap.constFind(static_cast<int>(kindVal));
        if (it != kindMap.cend() && it->total > 0)
            out.kindStats.push_back(*it);
    }

    out.slowestObjects = report.objects;
    std::stable_sort(out.slowestObjects.begin(), out.slowestObjects.end(),
                     [](const MigrationObjectResult &a, const MigrationObjectResult &b) {
                         return a.elapsedMs > b.elapsedMs;
                     });
    if (out.slowestObjects.size() > 15)
        out.slowestObjects.resize(15);

    // Build potential issues and risk analysis
    if (report.cancelled) {
        out.issues.push_back({QStringLiteral("high"), QStringLiteral("任务状态"),
                              QStringLiteral("迁移任务被手动中止或取消"),
                              QStringLiteral("任务在完成全部步骤前被取消，部分后续对象可能未创建或数据未写完。"),
                              QStringLiteral("检查未完成对象清单，必要时清理目标库后重新启动任务。")});
    } else if (report.paused) {
        out.issues.push_back({QStringLiteral("medium"), QStringLiteral("任务状态"),
                              QStringLiteral("迁移任务处于暂停状态"),
                              QStringLiteral("当前任务已保存断点，仍有对象或表数据尚未继续执行。"),
                              QStringLiteral("可通过「恢复迁移 / 恢复断点」从中断位置继续完成剩余对象。")});
    }

    if (out.unresolvedErrorCount > 0) {
        QStringList catParts;
        for (auto it = report.errorCategoryCounts.cbegin(); it != report.errorCategoryCounts.cend(); ++it) {
            if (it.value() > 0)
                catParts.append(quesail::trText(QStringLiteral("%1 %2 项")).arg(migrationErrorCategoryLabel(it.key())).arg(it.value()));
        }
        out.issues.push_back({QStringLiteral("high"), QStringLiteral("执行错误"),
                              quesail::trText(QStringLiteral("存在 %1 项未处理失败错误")).arg(out.unresolvedErrorCount),
                              catParts.isEmpty()
                                  ? QStringLiteral("部分结构 DDL 或数据写入在目标端执行失败。")
                                  : quesail::trText(QStringLiteral("错误分类分布：%1。")).arg(catParts.join(QStringLiteral("、"))),
                              QStringLiteral("在「待处理错误队列」查看完整错误 SQL 与建议操作，在线改写后单对象或批量重试。")});
    }

    if (out.failedRows > 0) {
        out.issues.push_back({QStringLiteral("high"), QStringLiteral("数据写入"),
                              quesail::trText(QStringLiteral("累计有 %1 行数据写入失败")).arg(out.failedRows),
                              QStringLiteral("表数据批次写入过程中遇到约束冲突、类型溢出或自增列插入限制。"),
                              QStringLiteral("核对失败表的字段长度/类型映射及数据冲突策略，修正后使用单表重迁或批量重试。")});
    }

    int rowDiffTables = 0;
    QStringList rowDiffNames;
    for (const auto &rc : report.verification.rowCounts) {
        if (!rc.matched) {
            ++rowDiffTables;
            if (rowDiffNames.size() < 4)
                rowDiffNames.append(QStringLiteral("%1(%2->%3)").arg(rc.tableName).arg(rc.sourceRows).arg(rc.targetRows));
        }
    }
    if (rowDiffTables > 0) {
        out.issues.push_back({QStringLiteral("high"), QStringLiteral("行数校验"),
                              quesail::trText(QStringLiteral("%1 张表源端与目标端行数不一致")).arg(rowDiffTables),
                              quesail::trText(QStringLiteral("差异示例：%1")).arg(rowDiffNames.join(QStringLiteral("、"))),
                              QStringLiteral("查看对应表的数据过滤条件（WHERE）或错误记录，核对缺失数据后进行单表重迁。")});
    }

    int sampleDiffTables = 0;
    QStringList sampleDiffNames;
    for (const auto &sd : report.verification.sampledDiffs) {
        if (sd.mismatchedRows > 0) {
            ++sampleDiffTables;
            if (sampleDiffNames.size() < 4)
                sampleDiffNames.append(quesail::trText(QStringLiteral("%1(差异 %2/%3 行)")).arg(sd.tableName).arg(sd.mismatchedRows).arg(sd.sampledRows));
        }
    }
    if (sampleDiffTables > 0) {
        out.issues.push_back({QStringLiteral("high"), QStringLiteral("抽样数据比对"),
                              quesail::trText(QStringLiteral("%1 张表抽样比对存在数据值差异")).arg(sampleDiffTables),
                              quesail::trText(QStringLiteral("存在差异的表：%1")).arg(sampleDiffNames.join(QStringLiteral("、"))),
                              QStringLiteral("在「迁移后数据校验 → 抽样数据比对」查看两端字段类型与核对查询 SQL 并排查精度/字符集问题。")});
    }

    int invalidRoutines = 0;
    for (const auto &rc : report.verification.routineChecks) {
        if (!rc.valid)
            ++invalidRoutines;
    }
    if (invalidRoutines > 0) {
        out.issues.push_back({QStringLiteral("medium"), QStringLiteral("例程与视图编译"),
                              quesail::trText(QStringLiteral("%1 个视图/函数/存储过程编译无效")).arg(invalidRoutines),
                              QStringLiteral("目标库系统视图检测显示部分例程或视图处于 INVALID 或不可查询状态。"),
                              QStringLiteral("确认依赖对象已就绪，或利用「AI 修复建议」改写目标方言语法后重新编译。")});
    }

    int missingFks = 0;
    for (const auto &fk : report.verification.foreignKeyChecks) {
        if (!fk.existsInTarget)
            ++missingFks;
    }
    if (missingFks > 0) {
        out.issues.push_back({QStringLiteral("high"), QStringLiteral("外键完整性"),
                              quesail::trText(QStringLiteral("目标库缺失 %1 个外键约束")).arg(missingFks),
                              QStringLiteral("S6 外键补全阶段可能因脏数据违背参照完整性或引用表缺失而未能创建外键。"),
                              QStringLiteral("清理或补齐父子表关联数据，或在全部对象页查看外键失败 SQL 并补执行。")});
    }

    int mismatched = 0, uncertain = 0;
    for (const auto &item : report.objects) {
        if (item.semanticAudit.check == SemanticCheck::Mismatch)
            ++mismatched;
        if (item.semanticAudit.check == SemanticCheck::Inconclusive)
            ++uncertain;
    }
    if (mismatched || uncertain)
        out.issues.push_back({mismatched ? QStringLiteral("high") : QStringLiteral("medium"),
            QStringLiteral("对象语义校验"), quesail::trText(QStringLiteral("有 %1 项不一致，%2 项无法确认")).arg(mismatched).arg(uncertain),
            QStringLiteral("已创建的对象仍可能与源定义有差异。"),
            QStringLiteral("在对象详情核对索引键、唯一性或视图输出列。")});

    QStringList skippedStorageDetails;
    QString skippedRecommendation;
    for (const auto &objRes : report.objects) {
        if (objRes.status == QLatin1String("skipped") && !objRes.schemaApplied &&
            (objRes.disposition == ConversionDisposition::Skippable ||
             objRes.disposition == ConversionDisposition::Degradable ||
             !objRes.incompatibilityCategory.trimmed().isEmpty())) {
            const QString typeText = objRes.storageTypeLabel.trimmed().isEmpty()
                                         ? migrationObjectKindLabel(objRes.kind)
                                         : objRes.storageTypeLabel.trimmed();
            skippedStorageDetails.append(QStringLiteral("%1（%2）").arg(objRes.objectName, typeText));
            if (skippedRecommendation.isEmpty() && !objRes.migrationRecommendation.trimmed().isEmpty())
                skippedRecommendation = objRes.migrationRecommendation.trimmed();
        }
    }
    if (!skippedStorageDetails.isEmpty()) {
        out.issues.push_back({QStringLiteral("low"),
                              QStringLiteral("物理存储兼容"),
                              quesail::trText(QStringLiteral("已跳过 %1 项物理存储能力不兼容对象")).arg(skippedStorageDetails.size()),
                              quesail::trText(QStringLiteral("已跳过：%1。可能影响分析或检索性能，不影响表结构、主键及数据完整性。"))
                                  .arg(skippedStorageDetails.join(QStringLiteral("、"))),
                              skippedRecommendation.isEmpty()
                                  ? QStringLiteral("迁移完成后根据实际查询负载优化索引。")
                                  : skippedRecommendation});
    }

    if (out.warningCount > 0) {
        out.issues.push_back({QStringLiteral("medium"), QStringLiteral("结构告警"),
                              quesail::trText(QStringLiteral("%1 个对象存在方言转换或兼容性告警")).arg(out.warningCount),
                              QStringLiteral("部分数据类型、默认值表达式或触发器定义在跨库转换时采用了近似映射。"),
                              QStringLiteral("逐一复核「警告」状态对象的目标 DDL 与业务语义，确认无误后可点击确认告警已处理。")});
    }

    int preCheckWarns = 0;
    int preCheckBlockers = 0;
    for (const auto &pc : report.preChecks) {
        if (pc.severity == PreCheckSeverity::Blocker && !pc.userOverridden)
            ++preCheckBlockers;
        else if (pc.severity == PreCheckSeverity::Warning)
            ++preCheckWarns;
    }
    if (preCheckBlockers > 0 || preCheckWarns > 0) {
        out.issues.push_back({preCheckBlockers > 0 ? QStringLiteral("medium") : QStringLiteral("info"),
                              QStringLiteral("迁移前预检查"),
                              quesail::trText(QStringLiteral("预检查记录到 %1 项阻塞 / %2 项警告")).arg(preCheckBlockers).arg(preCheckWarns),
                              QStringLiteral("字符集兼容性、无主键表或外键循环引用等因素可能影响迁移精度或断点续迁。"),
                              QStringLiteral("重点复查预检查警告清单，必要时在生产切流前修正目标库初始化参数。")});
    }

    // Performance bottleneck observation
    if (out.totalElapsedMs >= 100) {
        MigrationPhaseTimingStat dominant;
        for (const auto &pt : out.phaseTimings) {
            if (pt.elapsedMs > dominant.elapsedMs)
                dominant = pt;
        }
        if (dominant.sharePercent >= 55.0) {
            QString hint = quesail::trText(QStringLiteral("当前任务整体执行耗时主要集中在「%1」，占比 %2%（%3 ms）。"))
                               .arg(dominant.label)
                               .arg(QString::number(dominant.sharePercent, 'f', 1))
                               .arg(dominant.elapsedMs);
            QString suggest = QStringLiteral("可结合后续耗时排行进一步优化大数据量表或复杂索引的迁移批次与并行策略。");
            if (dominant.key == QLatin1String("S5"))
                suggest = QStringLiteral("可适当提高并发线程数、增大单批提交行数或对大表启用分段切分以提升吞吐。");
            else if (dominant.key == QLatin1String("S6_INDEX") || dominant.key == QLatin1String("S6_FK"))
                suggest = QStringLiteral("大表在数据写入后集中建索引/外键已避免逐行检查开销；若仍较慢，建议提升目标库排序内存。");
            out.issues.push_back({QStringLiteral("info"), QStringLiteral("性能瓶颈分析"),
                                  quesail::trText(QStringLiteral("耗时主要集中在 %1")).arg(dominant.label), hint, suggest});
        }
    }

    if (out.sourceTotalBytes > 0 && out.targetTotalBytes > 0 && out.storageRatio >= 1.5) {
        out.issues.push_back({QStringLiteral("info"), QStringLiteral("空间占用分析"),
                              quesail::trText(QStringLiteral("目标库占用空间约为源库的 %1 倍")).arg(QString::number(out.storageRatio, 'f', 2)),
                              quesail::trText(QStringLiteral("源库约 %1，迁移后目标占用 %2（包含字段扩容、字符集编码及索引开销）。"))
                                  .arg(formatMigrationBytes(out.sourceTotalBytes), formatMigrationBytes(out.targetTotalBytes)),
                              QStringLiteral("如目标存储空间紧张，可复核 VARCHAR 倍率、LOB 存储页设置或清理冗余二级索引。")});
    }

    // Health score computation (0..100)
    double score = 100.0;
    if (report.cancelled)
        score -= 35.0;
    else if (report.paused)
        score -= 15.0;
    score -= (100.0 - out.objectSuccessRatePercent) * 0.45;
    score -= qMin(25.0, out.unresolvedErrorCount * 5.0);
    score -= qMin(15.0, (out.failedRows > 0 ? 5.0 : 0.0) + rowDiffTables * 4.0 + sampleDiffTables * 5.0);
    score -= qMin(10.0, invalidRoutines * 3.0 + missingFks * 4.0);
    score -= qMin(8.0, out.warningCount * 1.5);
    out.healthScore = qBound(0, static_cast<int>(std::lround(score)), 100);

    if (out.healthScore >= 90 && out.unresolvedErrorCount == 0 && !report.cancelled && !report.paused &&
        rowDiffTables == 0 && sampleDiffTables == 0 && missingFks == 0) {
        out.healthGrade = QStringLiteral("优秀");
    } else if (out.healthScore >= 75) {
        out.healthGrade = QStringLiteral("良好");
    } else if (out.healthScore >= 50) {
        out.healthGrade = QStringLiteral("存在风险");
    } else {
        out.healthGrade = QStringLiteral("需重点修复");
    }

    auto fmtMs = [](qint64 ms) -> QString {
        if (ms < 1000)
            return QStringLiteral("%1 ms").arg(ms);
        if (ms < 60000)
            return QStringLiteral("%1 s").arg(QString::number(static_cast<double>(ms) / 1000.0, 'f', 2));
        const qint64 sec = ms / 1000;
        return QStringLiteral("%1m %2s").arg(sec / 60).arg(sec % 60);
    };

    QString overallEval;
    if (report.cancelled) {
        overallEval = QStringLiteral("迁移过程在未全部完成前被取消，当前仅部分对象与数据到达目标库。");
    } else if (report.paused) {
        overallEval = QStringLiteral("迁移过程已按断点暂停，已完成部分已安全落盘并等待续迁。");
    } else if (out.unresolvedErrorCount == 0 && rowDiffTables == 0 && sampleDiffTables == 0 && missingFks == 0) {
        overallEval = quesail::trText(out.warningCount > 0
                          ? QStringLiteral("整体迁移流程顺利完成，核心结构与数据均已准确落地，仅存在少量跨库转换告警需复核。")
                          : QStringLiteral("整体迁移流程运行顺畅，所有对象结构、表数据、索引外键及一致性校验均高质量通过。"));
    } else {
        overallEval = quesail::trText(QStringLiteral("迁移过程已完成主体传输，但检测到未解决错误或校验差异，建议按待处理清单逐项闭环修复后再切流。"));
    }

    QString targetSpaceStr = out.targetTotalBytes > 0 ? formatMigrationBytes(out.targetTotalBytes) : quesail::trText(QStringLiteral("未采集"));
    QString sourceSpaceStr = out.sourceTotalBytes > 0 ? formatMigrationBytes(out.sourceTotalBytes) : quesail::trText(QStringLiteral("未采集"));
    out.executiveSummary = quesail::trText(QStringLiteral("综合评估【%1 · %2分】：%3 共处理 %4 条迁移项（结构对象 %5 个，其中已成功创建 %6 个；数据表 %7 张），成功 %8 / 告警 %9 / 失败 %10 / 跳过 %11，累计迁移数据 %12 行（均速 %13 行/秒）。总耗时 %14（对象结构 %15、数据迁移 %16、加索引 %17、加约束 %18、加外键 %19、后置校验 %20）；空间占用方面，源库约 %21，迁移后目标库实际占用 %22。"))
        .arg(quesail::trText(out.healthGrade))
        .arg(out.healthScore)
        .arg(overallEval)
        .arg(out.totalItems)
        .arg(out.schemaObjectCount)
        .arg(out.createdObjectCount)
        .arg(out.dataTableCount)
        .arg(out.successCount + out.resolvedCount)
        .arg(out.warningCount)
        .arg(out.failedCount)
        .arg(out.skippedCount)
        .arg(out.migratedRows)
        .arg(out.throughputRowsPerSec > 0.0 ? QString::number(out.throughputRowsPerSec, 'f', 1) : QStringLiteral("0"))
        .arg(fmtMs(out.totalElapsedMs),
             fmtMs(out.schemaElapsedMs),
             fmtMs(out.dataElapsedMs),
             fmtMs(out.indexElapsedMs),
             fmtMs(out.constraintElapsedMs),
             fmtMs(out.foreignKeyElapsedMs),
             fmtMs(out.verifyElapsedMs),
             sourceSpaceStr,
             targetSpaceStr);

    return out;
}

QString renderMigrationReportHtml(const MigrationTaskReport &report) {
    auto esc = [](const QString &s) { return s.toHtmlEscaped(); };
    auto fmtMs = [](qint64 ms) -> QString {
        if (ms < 1000)
            return QStringLiteral("%1 ms").arg(ms);
        if (ms < 60000)
            return QStringLiteral("%1 s (%2 ms)").arg(QString::number(static_cast<double>(ms) / 1000.0, 'f', 2)).arg(ms);
        const qint64 sec = ms / 1000;
        return QStringLiteral("%1m %2s (%3 ms)").arg(sec / 60).arg(sec % 60).arg(ms);
    };
    auto htmlBar = [](double pct, const QString &color) -> QString {
        const int w = qBound(0, static_cast<int>(std::lround(pct)), 100);
        const QString fill = (w > 0)
                                 ? QStringLiteral("<td width=\"%1%\" style=\"background:%2;height:10px;\"></td>").arg(w).arg(color)
                                 : QString{};
        const QString rest = (w < 100)
                                 ? QStringLiteral("<td width=\"%1%\" style=\"background:#e5e7eb;height:10px;\"></td>").arg(100 - w)
                                 : QString{};
        return QStringLiteral("<table width=\"100%\" cellspacing=\"0\" cellpadding=\"0\" style=\"border:0;margin:0;\"><tr>%1%2</tr></table>")
            .arg(fill, rest);
    };

    const MigrationReportAnalysis a = analyzeMigrationReport(report);
    const QString stateText = report.cancelled ? QStringLiteral("已取消")
                                               : (report.paused ? QStringLiteral("已暂停（可断点续传）")
                                                                : (a.unresolvedErrorCount == 0 ? QStringLiteral("全部完成") : QStringLiteral("完成（含失败项）")));
    const QString gradeColor = (a.healthScore >= 90) ? QStringLiteral("#1a7f37")
                                                     : ((a.healthScore >= 75) ? QStringLiteral("#0969da")
                                                                              : ((a.healthScore >= 50) ? QStringLiteral("#9a6700")
                                                                                                       : QStringLiteral("#cf222e")));
    const QString srcVer = report.sourceVersion.trimmed().isEmpty() ? QString{} : QStringLiteral(" ") + report.sourceVersion.trimmed();
    const QString dstVer = report.targetVersion.trimmed().isEmpty() ? QString{} : QStringLiteral(" ") + report.targetVersion.trimmed();

    QString html;
    html.reserve(32768);
    html += QStringLiteral(
        "<!DOCTYPE html><html lang=\"zh-CN\"><head><meta charset=\"UTF-8\">"
        "<title>Quesail 异构数据库迁移分析报告</title>"
        "<style>"
        "body{font-family:-apple-system,BlinkMacSystemFont,'PingFang SC','Segoe UI',sans-serif;margin:24px;color:#1f2328;background:#ffffff;}"
        "h1{font-size:20px;margin:0 0 6px 0;} h2{font-size:14px;margin:20px 0 8px 0;border-bottom:1px solid #d0d7de;padding-bottom:4px;color:#0f172a;}"
        ".meta{color:#57606a;font-size:12px;margin-bottom:12px;line-height:1.6;}"
        ".summary-box{border:1px solid #d0d7de;background:#f8fafc;padding:12px 14px;margin-bottom:14px;font-size:12px;line-height:1.65;}"
        "table.data{width:100%;border-collapse:collapse;font-size:12px;margin-bottom:12px;}"
        "table.data th,table.data td{border:1px solid #d0d7de;padding:6px 8px;text-align:left;vertical-align:middle;}"
        "table.data th{background:#f1f5f9;font-weight:600;color:#1e293b;}"
        "table.kpi{width:100%;border-collapse:separate;border-spacing:6px;margin-bottom:12px;}"
        "table.kpi td{border:1px solid #d0d7de;background:#f8fafc;padding:8px 10px;width:25%;vertical-align:top;}"
        ".k{font-size:11px;color:#64748b;} .v{font-size:15px;font-weight:700;color:#0f172a;margin:3px 0;} .sub{font-size:11px;color:#475569;}"
        ".ok{color:#1a7f37;font-weight:600;} .warn{color:#9a6700;font-weight:600;} .err{color:#cf222e;font-weight:600;} .info{color:#0969da;font-weight:600;}"
        "code{background:#f1f5f9;padding:1px 4px;font-family:ui-monospace,monospace;font-size:11px;}"
        "</style></head><body>");

    const auto trH = [&](const QString &s) { return esc(quesail::trText(s)); };
    const auto headerRow = [&](std::initializer_list<const char *> cols) {
        QString r = QStringLiteral("<table class=\"data\"><thead><tr>");
        for (const char *c : cols)
            r += QStringLiteral("<th>%1</th>").arg(trH(QString::fromUtf8(c)));
        r += QStringLiteral("</tr></thead><tbody>");
        return r;
    };

    html += QStringLiteral("<h1>%1</h1>").arg(trH(QStringLiteral("Quesail 跨库迁移详细分析报告")));
    html += QStringLiteral("<div class=\"meta\">%1 · %2<br>%3</div>")
                .arg(quesail::trText(QStringLiteral("任务 ID: %1 · 源库: %2 (%3%4) → 目标库: %5 (%6%7)"))
                         .arg(QStringLiteral("<code>%1</code>").arg(esc(report.taskId)),
                              QStringLiteral("<b>%1</b>").arg(esc(report.sourceName)),
                              esc(databaseKindName(report.sourceDriver)), esc(srcVer),
                              QStringLiteral("<b>%1</b>").arg(esc(report.targetName)),
                              esc(databaseKindName(report.targetDriver)), esc(dstVer)),
                     trH(report.modeSummary),
                     quesail::trText(QStringLiteral("开始: %1 · 结束: %2 · 执行状态: %3"))
                         .arg(esc(report.startedAt),
                              esc(report.finishedAt),
                              QStringLiteral("<b>%1</b>").arg(trH(stateText))));

    // Executive Summary Box
    html += QStringLiteral("<div class=\"summary-box\"><div style=\"font-size:14px;font-weight:700;color:%1;margin-bottom:4px;\">%2</div>%3</div>")
                .arg(gradeColor,
                     quesail::trText(QStringLiteral("迁移健康度评分：%1 / 100（%2） · 对象成功率：%3%"))
                         .arg(a.healthScore)
                         .arg(trH(a.healthGrade), QString::number(a.objectSuccessRatePercent, 'f', 1)),
                     trH(a.executiveSummary));

    // AI Health Summary & Pre-Go-Live Checklist (Phase 2)
    if (!report.aiHealthSummary.trimmed().isEmpty()
        || !report.aiResidualRisks.isEmpty()
        || !report.aiPreGoLiveChecklist.isEmpty()
        || !report.aiIndexRecommendations.isEmpty()) {
        auto renderListBlock = [&](const QString &heading, const QStringList &items) {
            if (items.isEmpty())
                return;
            html += QStringLiteral("<div style=\"margin-top:8px;\"><b>%1</b><ul style=\"margin:4px 0 4px 18px;padding:0;\">")
                        .arg(trH(heading));
            for (const QString &item : items) {
                if (!item.trimmed().isEmpty())
                    html += QStringLiteral("<li>%1</li>").arg(trH(item));
            }
            html += QStringLiteral("</ul></div>");
        };
        html += QStringLiteral("<h2>%1</h2>").arg(trH(QStringLiteral("AI 迁移健康总结与上线前检查清单")));
        html += QStringLiteral("<div class=\"summary-box\">");
        if (!report.aiHealthSummary.trimmed().isEmpty()) {
            html += QStringLiteral("<div style=\"font-weight:600;color:#0f172a;margin-bottom:4px;\">%1</div><div>%2</div>")
                        .arg(trH(QStringLiteral("AI 综合诊断结论")), trH(report.aiHealthSummary));
        }
        renderListBlock(QStringLiteral("遗留风险与注意事项"), report.aiResidualRisks);
        renderListBlock(QStringLiteral("上线前核对清单"), report.aiPreGoLiveChecklist);
        renderListBlock(QStringLiteral("迁移后索引与存储优化建议"), report.aiIndexRecommendations);
        html += QStringLiteral("</div>");
    }

    // KPI Cards Table (2 rows x 4 cols)
    const QString srcSpaceText = a.sourceTotalBytes > 0 ? formatMigrationBytes(a.sourceTotalBytes)
                                                      : quesail::trText(QStringLiteral("未采集"));
    const QString tgtSpaceText = a.targetTotalBytes > 0 ? formatMigrationBytes(a.targetTotalBytes)
                                                      : quesail::trText(QStringLiteral("未采集"));
    const QString ratioSub = a.storageRatio > 0.0
                                 ? quesail::trText(QStringLiteral("源库 %1 · 倍率 %2x")).arg(srcSpaceText, QString::number(a.storageRatio, 'f', 2))
                                 : quesail::trText(QStringLiteral("源库 %1")).arg(srcSpaceText);

    html += QStringLiteral("<table class=\"kpi\"><tr>"
                           "<td><div class=\"k\">%1</div><div class=\"v\">%2 / %3</div><div class=\"sub\">%4</div></td>"
                           "<td><div class=\"k\">%5</div><div class=\"v\">%6</div><div class=\"sub\">%7</div></td>"
                           "<td><div class=\"k\">%8</div><div class=\"v\"><span class=\"ok\">%9</span> / <span class=\"err\">%10</span></div><div class=\"sub\">%11</div></td>"
                           "<td><div class=\"k\">%12</div><div class=\"v\">%13</div><div class=\"sub\">S4 %14 · S5 %15</div></td>"
                           "</tr><tr>"
                           "<td><div class=\"k\">%16</div><div class=\"v\">%17</div><div class=\"sub\">%18</div></td>"
                           "<td><div class=\"k\">%19</div><div class=\"v\">%20</div><div class=\"sub\">%21</div></td>"
                           "<td><div class=\"k\">%22</div><div class=\"v\">%23</div><div class=\"sub\">%24</div></td>"
                           "<td><div class=\"k\">%25</div><div class=\"v\">%26</div><div class=\"sub\">%27</div></td>"
                           "</tr></table>")
                .arg(trH(QStringLiteral("迁移总条目 / 结构对象")))
                .arg(a.totalItems)
                .arg(a.schemaObjectCount)
                .arg(esc(quesail::trText(QStringLiteral("已创建结构对象 %1 个 · 数据表 %2 张")).arg(a.createdObjectCount).arg(a.dataTableCount)),
                     trH(QStringLiteral("迁移数据总量与速率")),
                     esc(quesail::trText(QStringLiteral("%1 行")).arg(a.migratedRows)),
                     esc(quesail::trText(QStringLiteral("失败 %1 行 · 均速 %2 行/秒"))
                             .arg(a.failedRows)
                             .arg(a.throughputRowsPerSec > 0.0 ? QString::number(a.throughputRowsPerSec, 'f', 1) : QStringLiteral("0"))),
                     trH(QStringLiteral("对象结果分布")),
                     esc(quesail::trText(QStringLiteral("%1 成功")).arg(a.successCount + a.resolvedCount)),
                     esc(quesail::trText(QStringLiteral("%1 失败")).arg(a.failedCount)),
                     esc(quesail::trText(QStringLiteral("告警 %1 · 跳过 %2 · 已修复 %3")).arg(a.warningCount).arg(a.skippedCount).arg(a.resolvedCount)))
                .arg(trH(QStringLiteral("迁移总耗时")),
                     esc(fmtMs(a.totalElapsedMs)),
                     esc(fmtMs(a.schemaElapsedMs)),
                     esc(fmtMs(a.dataElapsedMs)),
                     trH(QStringLiteral("加索引耗时 (S6)")),
                     esc(fmtMs(a.indexElapsedMs)),
                     trH(QStringLiteral("二级索引 / 唯一索引重建耗时")),
                     trH(QStringLiteral("加约束与外键耗时 (S6)")),
                     esc(fmtMs(a.postConstraintsElapsedMs)),
                     esc(quesail::trText(QStringLiteral("加外键 %1 · 加约束 %2"))
                             .arg(fmtMs(a.foreignKeyElapsedMs), fmtMs(a.constraintElapsedMs))),
                     trH(QStringLiteral("后置校验耗时 (S7)")),
                     esc(fmtMs(a.verifyElapsedMs)),
                     trH(QStringLiteral("对象/行数/例程/抽样/外键校验")),
                     trH(QStringLiteral("迁移后目标占用空间")),
                     esc(tgtSpaceText),
                     esc(ratioSub));

    // Phase Timing Visual Chart Table
    html += QStringLiteral("<h2>%1</h2><table class=\"data\"><thead><tr><th>%2</th><th>%3</th><th>%4</th><th width=\"36%\">%5</th></tr></thead><tbody>")
                .arg(trH(QStringLiteral("一、全流程耗时拆解与可视化分布")),
                     trH(QStringLiteral("执行阶段")),
                     trH(QStringLiteral("耗时")),
                     trH(QStringLiteral("占比")),
                     trH(QStringLiteral("时间占比图示")));
    const QHash<QString, QString> phaseColors{
        {QStringLiteral("S4"), QStringLiteral("#2563eb")},
        {QStringLiteral("S5"), QStringLiteral("#16a34a")},
        {QStringLiteral("S6_INDEX"), QStringLiteral("#9333ea")},
        {QStringLiteral("S6_CONSTRAINT"), QStringLiteral("#0891b2")},
        {QStringLiteral("S6_FK"), QStringLiteral("#ea580c")},
        {QStringLiteral("S7"), QStringLiteral("#4f46e5")},
    };
    for (const auto &pt : a.phaseTimings) {
        html += QStringLiteral("<tr><td>%1</td><td>%2</td><td>%3%</td><td>%4</td></tr>")
                    .arg(trH(pt.label),
                         esc(fmtMs(pt.elapsedMs)),
                         QString::number(pt.sharePercent, 'f', 1),
                         htmlBar(pt.sharePercent, phaseColors.value(pt.key, QStringLiteral("#3b82f6"))));
    }
    html += QStringLiteral("</tbody></table>");

    // Object Kind Breakdown
    if (!a.kindStats.isEmpty()) {
        html += QStringLiteral("<h2>%1</h2><table class=\"data\"><thead><tr><th>%2</th><th>%3</th><th>%4</th><th>%5</th><th>%6</th><th>%7</th><th>%8</th><th>%9</th><th width=\"26%\">%10</th></tr></thead><tbody>")
                    .arg(trH(QStringLiteral("二、各类对象迁移结果统计")),
                         trH(QStringLiteral("对象类型")),
                         trH(QStringLiteral("总数")),
                         trH(QStringLiteral("成功")),
                         trH(QStringLiteral("告警")),
                         trH(QStringLiteral("失败")),
                         trH(QStringLiteral("跳过")),
                         trH(QStringLiteral("已修复")),
                         trH(QStringLiteral("累计耗时")),
                         trH(QStringLiteral("成功率图示")));
        for (const auto &ks : a.kindStats) {
            const int denom = qMax(1, ks.total - ks.skipped);
            const double rate = qBound(0.0, 100.0 * static_cast<double>(ks.success + ks.warning + ks.resolved) / denom, 100.0);
            html += QStringLiteral("<tr><td>%1</td><td>%2</td><td class=\"ok\">%3</td><td class=\"warn\">%4</td><td class=\"err\">%5</td><td>%6</td><td>%7</td><td>%8</td><td>%9</td></tr>")
                        .arg(trH(migrationObjectKindLabel(ks.kind)))
                        .arg(ks.total).arg(ks.success).arg(ks.warning).arg(ks.failed).arg(ks.skipped).arg(ks.resolved)
                        .arg(esc(fmtMs(ks.totalElapsedMs)))
                        .arg(htmlBar(rate, ks.failed > 0 ? QStringLiteral("#f59e0b") : QStringLiteral("#16a34a")));
        }
        html += QStringLiteral("</tbody></table>");
    }

    // Potential Issues & Risk Analysis
    html += QStringLiteral("<h2>%1</h2>").arg(trH(QStringLiteral("三、迁移过程诊断与潜在问题分析")));
    if (a.issues.isEmpty()) {
        html += QStringLiteral("<div class=\"summary-box\" style=\"border-color:#bbf7d0;background:#f0fdf4;color:#166534;\">%1</div>")
                    .arg(trH(QStringLiteral("本次迁移未检测到阻断性异常、数据一致性差异或外键/例程失效问题，可按正常上线流程安排后续切流。")));
    } else {
        html += headerRow({"级别", "问题分类", "问题描述", "详细分析", "改进建议"});
        for (const auto &iss : a.issues) {
            const QString cls = (iss.severity == QLatin1String("high")) ? QStringLiteral("err")
                                                                        : ((iss.severity == QLatin1String("medium")) ? QStringLiteral("warn") : QStringLiteral("info"));
            const QString sevLabel = (iss.severity == QLatin1String("high")) ? QStringLiteral("高风险")
                                                                             : ((iss.severity == QLatin1String("medium")) ? QStringLiteral("警告") : QStringLiteral("分析建议"));
            html += QStringLiteral("<tr><td class=\"%1\">%2</td><td>%3</td><td><b>%4</b></td><td>%5</td><td>%6</td></tr>")
                        .arg(cls, trH(sevLabel), trH(iss.category), trH(iss.title), trH(iss.detail), trH(iss.suggestion));
        }
        html += QStringLiteral("</tbody></table>");
    }

    // Slowest Objects Top 15
    if (!a.slowestObjects.isEmpty()) {
        const qint64 maxObjMs = qMax<qint64>(1, a.slowestObjects.first().elapsedMs);
        html += QStringLiteral("<h2>%1</h2><table class=\"data\"><thead><tr><th>#</th><th>%2</th><th>%3</th><th>%4</th><th>%5</th><th>%6</th><th width=\"26%\">%7</th></tr></thead><tbody>")
                    .arg(esc(quesail::trText(QStringLiteral("四、最慢对象耗时排行（Top %1）")).arg(a.slowestObjects.size())),
                         trH(QStringLiteral("对象")),
                         trH(QStringLiteral("类型")),
                         trH(QStringLiteral("状态")),
                         trH(QStringLiteral("写入行数")),
                         trH(QStringLiteral("耗时")),
                         trH(QStringLiteral("相对耗时图示")));
        for (int i = 0; i < a.slowestObjects.size(); ++i) {
            const auto &obj = a.slowestObjects[i];
            const double relPct = (100.0 * static_cast<double>(qMax<qint64>(0, obj.elapsedMs))) / static_cast<double>(maxObjMs);
            html += QStringLiteral("<tr><td>%1</td><td>%2</td><td>%3</td><td>%4</td><td>%5</td><td>%6</td><td>%7</td></tr>")
                        .arg(i + 1)
                        .arg(esc(obj.schema.isEmpty() ? obj.objectName : obj.schema + QLatin1Char('.') + obj.objectName),
                             trH(migrationObjectKindLabel(obj.kind)),
                             trH(obj.status))
                        .arg(obj.migratedRows)
                        .arg(esc(fmtMs(obj.elapsedMs)),
                             htmlBar(relPct, QStringLiteral("#2563eb")));
        }
        html += QStringLiteral("</tbody></table>");
    }

    if (!report.errorCategoryCounts.isEmpty()) {
        html += QStringLiteral("<h2>%1</h2>").arg(trH(QStringLiteral("五、错误分类统计")))
                + headerRow({"错误类别", "次数"});
        for (auto it = report.errorCategoryCounts.cbegin(); it != report.errorCategoryCounts.cend(); ++it) {
            html += QStringLiteral("<tr><td>%1</td><td class=\"err\">%2</td></tr>")
                        .arg(trH(migrationErrorCategoryLabel(it.key())))
                        .arg(it.value());
        }
        html += QStringLiteral("</tbody></table>");
    }

    if (!report.objects.isEmpty()) {
        const qint64 objTimeDenom = qMax<qint64>(1, a.totalElapsedMs);
        html += QStringLiteral("<h2>%1</h2>")
                    .arg(esc(quesail::trText(QStringLiteral("六、逐对象迁移与耗时明细（共 %1 项）")).arg(report.objects.size())))
                + headerRow({"执行阶段", "对象", "类型", "源 → 目标", "状态",
                             "源行数", "写入行数", "目标行数", "耗时 (ms)", "耗时占比", "备注"});
        for (const auto &obj : report.objects) {
            const MigrationStage st = obj.stageOrder > 0
                                          ? static_cast<MigrationStage>(qBound(1, obj.stageOrder, 7))
                                          : migrationStageForKind(obj.kind);
            const QString cls = (obj.status == QLatin1String("failed"))
                                    ? QStringLiteral("err")
                                    : (obj.status == QLatin1String("warning") || obj.status == QLatin1String("skipped") ||
                                               obj.status == QLatin1String("pending") || obj.status == QLatin1String("cancelled")
                                           ? QStringLiteral("warn")
                                           : QStringLiteral("ok"));
            const double share = qBound(0.0, (100.0 * static_cast<double>(qMax<qint64>(0, obj.elapsedMs))) / objTimeDenom, 100.0);
            html += QStringLiteral("<tr><td>%1</td><td>%2</td><td>%3</td><td>%4 → %5</td><td class=\"%6\">%7</td>"
                                   "<td>%8</td><td>%9</td><td>%10</td><td>%11</td><td>%12%</td><td>%13</td></tr>")
                        .arg(trH(migrationStageShortLabel(st)),
                             esc(obj.schema.isEmpty() ? obj.objectName : obj.schema + QLatin1Char('.') + obj.objectName),
                             trH(migrationObjectKindLabel(obj.kind)),
                             esc(obj.objectName),
                             esc(obj.targetName.isEmpty() ? obj.objectName : obj.targetName),
                             cls,
                             trH(obj.status),
                             QString::number(obj.sourceRows),
                             QString::number(obj.migratedRows),
                             QString::number(obj.targetRows),
                             QString::number(obj.elapsedMs),
                             QString::number(share, 'f', 1),
                             trH(resultDetail(obj)));
        }
        html += QStringLiteral("</tbody></table>");
    }

    if (!report.verification.objectCounts.isEmpty() || !report.verification.rowCounts.isEmpty() ||
        !report.verification.routineChecks.isEmpty() || !report.verification.sampledDiffs.isEmpty() ||
        !report.verification.foreignKeyChecks.isEmpty()) {
        html += QStringLiteral("<h2>%1</h2>").arg(trH(QStringLiteral("七、迁移后一致性校验")));
        if (!report.verification.objectCounts.isEmpty()) {
            html += headerRow({"对象类型", "源数量", "目标存在数量"});
            for (const auto &oc : report.verification.objectCounts) {
                html += QStringLiteral("<tr><td>%1</td><td>%2</td><td>%3</td></tr>")
                            .arg(trH(migrationObjectKindLabel(oc.kind)))
                            .arg(oc.sourceCount)
                            .arg(oc.targetCount);
            }
            html += QStringLiteral("</tbody></table>");
        }
        if (!report.verification.rowCounts.isEmpty()) {
            html += headerRow({"表名", "源表行数", "目标表行数", "校验结果"});
            for (const auto &rc : report.verification.rowCounts) {
                html += QStringLiteral("<tr><td>%1</td><td>%2</td><td>%3</td><td class=\"%4\">%5</td></tr>")
                            .arg(esc(rc.schema.isEmpty() ? rc.tableName : rc.schema + QLatin1Char('.') + rc.tableName))
                            .arg(rc.sourceRows)
                            .arg(rc.targetRows)
                            .arg(rc.matched ? QStringLiteral("ok") : QStringLiteral("err"))
                            .arg(trH(rc.matched ? QStringLiteral("一致") : QStringLiteral("不一致")));
            }
            html += QStringLiteral("</tbody></table>");
        }
        if (!report.verification.routineChecks.isEmpty()) {
            html += headerRow({"例程/视图", "类型", "编译/状态"});
            for (const auto &rc : report.verification.routineChecks) {
                html += QStringLiteral("<tr><td>%1</td><td>%2</td><td class=\"%3\">%4</td></tr>")
                            .arg(esc(rc.schema + QLatin1Char('.') + rc.objectName),
                                 trH(migrationObjectKindLabel(rc.kind)),
                                 rc.valid ? QStringLiteral("ok") : QStringLiteral("err"),
                                 trH(rc.statusText));
            }
            html += QStringLiteral("</tbody></table>");
        }
        if (!report.verification.sampledDiffs.isEmpty()) {
            html += headerRow({"抽样表", "抽样行数", "差异行数", "示例"});
            for (const auto &sd : report.verification.sampledDiffs) {
                html += QStringLiteral("<tr><td>%1</td><td>%2</td><td class=\"%3\">%4</td><td>%5</td></tr>")
                            .arg(esc(sd.schema + QLatin1Char('.') + sd.tableName))
                            .arg(sd.sampledRows)
                            .arg(sd.mismatchedRows == 0 ? QStringLiteral("ok") : QStringLiteral("err"))
                            .arg(sd.mismatchedRows)
                            .arg(esc(sd.mismatchExamples.join(QStringLiteral("; "))));
            }
            html += QStringLiteral("</tbody></table>");
        }
        if (!report.verification.foreignKeyChecks.isEmpty()) {
            html += headerRow({"表", "外键约束", "引用表", "目标存在", "详情"});
            for (const auto &fk : report.verification.foreignKeyChecks) {
                html += QStringLiteral("<tr><td>%1</td><td>%2</td><td>%3</td><td class=\"%4\">%5</td><td>%6</td></tr>")
                            .arg(esc(fk.schema + QLatin1Char('.') + fk.tableName),
                                 esc(fk.constraintName.isEmpty() ? QStringLiteral("<unnamed>") : fk.constraintName),
                                 esc(fk.referenceTable),
                                 fk.existsInTarget ? QStringLiteral("ok") : QStringLiteral("err"),
                                 trH(fk.existsInTarget ? QStringLiteral("通过") : QStringLiteral("缺失")),
                                 trH(fk.detail));
            }
            html += QStringLiteral("</tbody></table>");
        }
    }

    if (!report.errors.isEmpty()) {
        html += QStringLiteral("<h2>%1</h2>").arg(trH(QStringLiteral("八、错误明细与恢复建议")))
                + headerRow({"对象", "阶段", "分类", "错误码", "错误信息", "重试次数", "建议操作"});
        for (const auto &e : report.errors) {
            html += QStringLiteral("<tr><td>%1</td><td>%2</td><td>%3</td><td><code>%4</code></td><td>%5</td><td>%6</td><td>%7</td></tr>")
                        .arg(esc(e.objectName),
                             trH(migrationPhaseLabel(e.phase)),
                             trH(migrationErrorCategoryLabel(e.category)),
                             esc(e.errorCode),
                             trH(e.rawMessage),
                             QString::number(e.retryCount),
                             trH(e.suggestedAction));
        }
        html += QStringLiteral("</tbody></table>");
    }

    html += QStringLiteral("</body></html>");
    return html;
}

bool exportMigrationReportCsv(const MigrationTaskReport &report, const QString &filePath, QString *errorOut) {
    if (filePath.trimmed().isEmpty()) {
        if (errorOut)
            *errorOut = QStringLiteral("导出路径为空");
        return false;
    }

    auto csvField = [](QString val) {
        const bool needsQuotes = val.contains(QLatin1Char(',')) || val.contains(QLatin1Char('"')) ||
                                 val.contains(QLatin1Char('\n')) || val.contains(QLatin1Char('\r'));
        if (needsQuotes) {
            val.replace(QLatin1Char('"'), QStringLiteral("\"\""));
            return QStringLiteral("\"") + val + QStringLiteral("\"");
        }
        return val;
    };

    QSaveFile file(filePath);
    if (!file.open(QIODevice::WriteOnly)) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("无法写入 CSV 文件：%1")).arg(file.errorString());
        return false;
    }

    QByteArray utf8;
    utf8.append("\xEF\xBB\xBF");
    QStringList lines;
    lines.append(QStringLiteral("Stage,ObjectKey,Schema,SourceName,TargetName,Kind,Status,SourceRows,MigratedRows,TargetRows,ElapsedMs,SchemaApplied,ErrorSummary"));
    for (const auto &obj : report.objects) {
        const MigrationStage st = obj.stageOrder > 0
                                      ? static_cast<MigrationStage>(qBound(1, obj.stageOrder, 7))
                                      : migrationStageForKind(obj.kind);
        const QStringList cols{
            csvField(migrationStageLabel(st)),
            csvField(obj.objectKey),
            csvField(obj.schema),
            csvField(obj.objectName),
            csvField(obj.targetName.isEmpty() ? obj.objectName : obj.targetName),
            csvField(migrationObjectKindLabel(obj.kind)),
            csvField(obj.status),
            QString::number(obj.sourceRows),
            QString::number(obj.migratedRows),
            QString::number(obj.targetRows),
            QString::number(obj.elapsedMs),
            obj.schemaApplied ? QStringLiteral("true") : QStringLiteral("false"),
            csvField(resultDetail(obj))
        };
        lines.append(cols.join(QLatin1Char(',')));
    }
    utf8.append(lines.join(QStringLiteral("\r\n")).toUtf8());
    utf8.append("\r\n");

    file.write(utf8);
    if (!file.commit()) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("提交 CSV 文件失败：%1")).arg(file.errorString());
        return false;
    }
    return true;
}


} // namespace quesail
