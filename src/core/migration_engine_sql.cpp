#include "dameng_utils.hpp"
#include "migration_engine_internal.hpp"
#include "migration_dialect_caps.hpp"
#include "migration_package_decompose.hpp"
#include "migration_procedural_lower.hpp"
#include "migration_query_rewrite.hpp"
#include "migration_sequence_emulation.hpp"
#include "quesail/migration_partition.hpp"
#include "quesail/sql/optimizer/ir_conversion.hpp"

namespace quesail {
namespace migration_detail {

bool isSqlIdentStart(QChar ch) { return ch.isLetter() || ch == QLatin1Char('_'); }
bool isSqlIdentChar(QChar ch) { return ch.isLetterOrNumber() || ch == QLatin1Char('_') || ch == QLatin1Char('$') || ch == QLatin1Char('#'); }
bool parseSqlIdentAt(const QString &sql, int pos, int &endPos, SqlIdentToken &out) {
    const int len = sql.size();
    if (pos < 0 || pos >= len)
        return false;
    const QChar ch = sql[pos];

    if (ch == QLatin1Char('`')) {
        int j = pos + 1;
        QString ident;
        while (j < len) {
            if (sql[j] == QLatin1Char('`')) {
                if (j + 1 < len && sql[j + 1] == QLatin1Char('`')) {
                    ident.append(QLatin1Char('`'));
                    j += 2;
                    continue;
                }
                endPos = j + 1;
                out = {sql.mid(pos, endPos - pos), ident, true};
                return !ident.isEmpty();
            }
            ident.append(sql[j++]);
        }
        return false;
    }

    if (ch == QLatin1Char('"')) {
        int j = pos + 1;
        QString ident;
        while (j < len) {
            if (sql[j] == QLatin1Char('"')) {
                if (j + 1 < len && sql[j + 1] == QLatin1Char('"')) {
                    ident.append(QLatin1Char('"'));
                    j += 2;
                    continue;
                }
                endPos = j + 1;
                out = {sql.mid(pos, endPos - pos), ident, true};
                return !ident.isEmpty();
            }
            ident.append(sql[j++]);
        }
        return false;
    }

    if ((ch == QLatin1Char('U') || ch == QLatin1Char('u')) && pos + 2 < len &&
        sql[pos + 1] == QLatin1Char('&') && sql[pos + 2] == QLatin1Char('"')) {
        int j = pos + 3;
        QString ident;
        while (j < len) {
            if (sql[j] == QLatin1Char('"')) {
                if (j + 1 < len && sql[j + 1] == QLatin1Char('"')) {
                    ident.append(QLatin1Char('"'));
                    j += 2;
                    continue;
                }
                endPos = j + 1;
                out = {sql.mid(pos, endPos - pos), ident, true};
                return !ident.isEmpty();
            }
            ident.append(sql[j++]);
        }
        return false;
    }

    if (ch == QLatin1Char('[')) {
        int j = pos + 1;
        QString ident;
        while (j < len) {
            if (sql[j] == QLatin1Char('\n') || sql[j] == QLatin1Char('\r'))
                return false;
            if (sql[j] == QLatin1Char(']')) {
                if (j + 1 < len && sql[j + 1] == QLatin1Char(']')) {
                    ident.append(QLatin1Char(']'));
                    j += 2;
                    continue;
                }
                endPos = j + 1;
                out = {sql.mid(pos, endPos - pos), ident, true};
                return !ident.isEmpty();
            }
            ident.append(sql[j++]);
        }
        return false;
    }

    if (isSqlIdentStart(ch)) {
        int j = pos + 1;
        while (j < len && isSqlIdentChar(sql[j]))
            ++j;
        endPos = j;
        const QString raw = sql.mid(pos, endPos - pos);
        out = {raw, raw, false};
        return true;
    }

    return false;
}

void rewriteSplitDdlQualifiers(TableSplitDdl &split,
                               const QStringList &sourceQualifiers,
                               const QString &targetQualifier,
                               DatabaseKind sourceKind,
                               DatabaseKind targetKind,
                               bool caseSensitive) {
    auto rw = [&](const QString &s) {
        return s.trimmed().isEmpty()
                   ? s
                   : rewriteSchemaAndDatabaseReferences(s, sourceQualifiers, targetQualifier,
                                                        sourceKind, targetKind, caseSensitive);
    };
    split.baseTableSql = rw(split.baseTableSql);
    split.primaryKeySql = rw(split.primaryKeySql);
    for (QString &s : split.uniqueIndexSqls)
        s = rw(s);
    for (QString &s : split.normalIndexSqls)
        s = rw(s);
    for (QString &s : split.constraintSqls)
        s = rw(s);
    for (QString &s : split.foreignKeySqls)
        s = rw(s);
}

QString composeStage2TableDdl(const TableSplitDdl &split) {
    const QString base = split.baseTableSql.trimmed();
    if (base.isEmpty())
        return {};
    const QString pk = split.primaryKeySql.trimmed();
    if (pk.isEmpty())
        return base;
    QString normalizedBase = base;
    if (!normalizedBase.endsWith(QLatin1Char(';')))
        normalizedBase += QLatin1Char(';');
    QString normalizedPk = pk;
    if (!normalizedPk.endsWith(QLatin1Char(';')))
        normalizedPk += QLatin1Char(';');
    return normalizedBase + QLatin1Char('\n') + normalizedPk;
}

bool manualTableDdlContainsSubObject(const QString &tableDdl, const TableSubObjectPlan &sub) {
    QString cleaned = tableDdl;
    cleaned.remove(QRegularExpression(QStringLiteral("/\\*[\\s\\S]*?\\*/")));
    cleaned.remove(QRegularExpression(QStringLiteral("(?m)--[^\\n]*")));
    cleaned = cleaned.trimmed();
    if (cleaned.isEmpty())
        return false;

    QStringList names;
    auto addName = [&names](const QString &n) {
        const QString t = n.trimmed();
        if (!t.isEmpty() && !names.contains(t, Qt::CaseInsensitive))
            names.append(t);
    };
    addName(sub.targetName);
    addName(sub.name);

    auto identPattern = [](const QString &name) -> QString {
        const QString esc = QRegularExpression::escape(name);
        return QStringLiteral("(?:[`\"\\[]%1[`\"\\]]|(?<![A-Za-z0-9_$])%1(?![A-Za-z0-9_$]))").arg(esc);
    };

    if (sub.kind == MigrationObjectKind::Index) {
        for (const QString &nm : names) {
            const QRegularExpression idxRx(
                QStringLiteral("\\bCREATE\\s+(?:UNIQUE\\s+)?INDEX\\s+(?:IF\\s+NOT\\s+EXISTS\\s+)?"
                               "(?:(?:[`\"\\[]?[^`\"\\[\\]\\s.]+[`\"\\]]?\\s*\\.\\s*)?)%1")
                    .arg(identPattern(nm)),
                QRegularExpression::CaseInsensitiveOption);
            if (idxRx.match(cleaned).hasMatch())
                return true;
        }
        return false;
    }

    if (sub.kind == MigrationObjectKind::ForeignKey) {
        const bool hasFkKeyword = QRegularExpression(QStringLiteral("\\bFOREIGN\\s+KEY\\b"),
                                                     QRegularExpression::CaseInsensitiveOption)
                                      .match(cleaned)
                                      .hasMatch();
        if (!hasFkKeyword)
            return false;
        if (names.isEmpty())
            return true;
        for (const QString &nm : names) {
            const QRegularExpression nameRx(identPattern(nm), QRegularExpression::CaseInsensitiveOption);
            if (nameRx.match(cleaned).hasMatch())
                return true;
        }
        return false;
    }

    if (sub.kind == MigrationObjectKind::Constraint) {
        for (const QString &nm : names) {
            const QRegularExpression ckRx(
                QStringLiteral("\\bCONSTRAINT\\s+%1").arg(identPattern(nm)),
                QRegularExpression::CaseInsensitiveOption);
            if (ckRx.match(cleaned).hasMatch())
                return true;
        }
        return false;
    }

    return false;
}

void normalizeForeignKeyReferenceTarget(TableObject &tobj,
                                        DatabaseKind targetKind,
                                        const QString &effTargetSchema,
                                        const QString &effTargetDatabase,
                                        const QStringList &sourceQualifiers,
                                        Qt::CaseSensitivity cs) {
    if (tobj.kind != TableObjectKind::ForeignKey)
        return;
    if (isSqliteFamily(targetKind)) {
        tobj.referenceSchema.clear();
        tobj.referenceDatabase.clear();
        return;
    }
    if (isMySqlFamily(targetKind)) {
        if (tobj.referenceSchema.trimmed().isEmpty() ||
            matchesAnyQualifier(tobj.referenceSchema, sourceQualifiers, cs)) {
            tobj.referenceSchema = effTargetSchema;
        }
        if (tobj.referenceDatabase.trimmed().isEmpty() ||
            matchesAnyQualifier(tobj.referenceDatabase, sourceQualifiers, cs)) {
            tobj.referenceDatabase = effTargetSchema;
        }
        return;
    }
    if (tobj.referenceSchema.trimmed().isEmpty() ||
        matchesAnyQualifier(tobj.referenceSchema, sourceQualifiers, cs)) {
        tobj.referenceSchema = effTargetSchema;
    }
    if (!tobj.referenceDatabase.trimmed().isEmpty() &&
        matchesAnyQualifier(tobj.referenceDatabase, sourceQualifiers, cs)) {
        tobj.referenceDatabase = effTargetDatabase;
    }
}

bool syncTableDefinitionFromMappings(MigrationObjectPlan &obj, DatabaseKind targetKind) {
    if (obj.kind != MigrationObjectKind::Table)
        return false;
    auto &tp = obj.tablePlan;
    if (tp.targetDefinition.columns.isEmpty() || tp.columnMappings.isEmpty())
        return false;

    bool changed = false;
    QHash<QString, QString> renamedCols;
    const int n = tp.targetDefinition.columns.size();
    for (int i = 0; i < n; ++i) {
        auto &col = tp.targetDefinition.columns[i];
        const ColumnTypeMapping *cm = nullptr;
        if (i < tp.columnMappings.size()) {
            const auto &cand = tp.columnMappings[i];
            const QString effCand = cand.effectiveTargetColumnName();
            if (effCand.compare(col.name, Qt::CaseInsensitive) == 0 ||
                cand.columnName.compare(col.name, Qt::CaseInsensitive) == 0 ||
                (!col.originalName.isEmpty() && cand.columnName.compare(col.originalName, Qt::CaseInsensitive) == 0) ||
                tp.columnMappings.size() == n) {
                cm = &cand;
            }
        }
        if (!cm) {
            for (const auto &cand : tp.columnMappings) {
                if (cand.effectiveTargetColumnName().compare(col.name, Qt::CaseInsensitive) == 0 ||
                    cand.columnName.compare(col.name, Qt::CaseInsensitive) == 0 ||
                    (!col.originalName.isEmpty() && cand.columnName.compare(col.originalName, Qt::CaseInsensitive) == 0)) {
                    cm = &cand;
                    break;
                }
            }
        }
        if (!cm)
            continue;

        const QString effName = cm->effectiveTargetColumnName().trimmed();
        if (!effName.isEmpty()) {
            if (!cm->columnName.trimmed().isEmpty() && effName != cm->columnName.trimmed())
                renamedCols.insert(cm->columnName.trimmed().toCaseFolded(), effName);
            if (col.name != effName) {
                renamedCols.insert(col.name.toCaseFolded(), effName);
                col.name = effName;
                changed = true;
            }
        }
        if (!cm->targetType.trimmed().isEmpty() && col.type != cm->targetType.trimmed()) {
            col.type = cm->targetType.trimmed();
            changed = true;
        }
    }

    if (!renamedCols.isEmpty()) {
        for (auto &tobj : tp.targetDefinition.objects) {
            bool objColsChanged = false;
            for (QString &c : tobj.columns) {
                const auto it = renamedCols.constFind(c.toCaseFolded());
                if (it != renamedCols.constEnd() && c != it.value()) {
                    c = it.value();
                    objColsChanged = true;
                    changed = true;
                }
            }
            if (objColsChanged && tobj.kind == TableObjectKind::Index && !tobj.columns.isEmpty()) {
                bool simpleList = tobj.expression.trimmed().isEmpty();
                if (!simpleList) {
                    try {
                        simpleList = (parseIdentifierList(tobj.expression, targetKind).size() == tobj.columns.size());
                    } catch (const std::exception &) {
                        simpleList = false;
                    }
                }
                if (simpleList)
                    tobj.expression = formatIdentifierList(tobj.columns, targetKind);
            }
        }
        for (QString &pk : obj.primaryKeyColumns) {
            const auto it = renamedCols.constFind(pk.toCaseFolded());
            if (it != renamedCols.constEnd() && pk != it.value()) {
                pk = it.value();
                changed = true;
            }
        }
    }
    return changed;
}

ResolvedTransferColumns resolveTransferColumns(const MigrationObjectPlan &obj,
                                               const TableDefinition &targetDef,
                                               DatabaseKind sourceKind,
                                               DatabaseKind targetKind,
                                               bool caseSensitive) {
    ResolvedTransferColumns out;
    const Qt::CaseSensitivity cs = caseSensitive ? Qt::CaseSensitive : Qt::CaseInsensitive;
    const auto &mappings = obj.tablePlan.columnMappings;

    auto findMapping = [&](int idx, const TableColumn &col) -> const ColumnTypeMapping * {
        if (idx >= 0 && idx < mappings.size()) {
            const auto &m = mappings[idx];
            const QString effTarget = m.effectiveTargetColumnName();
            if (effTarget.compare(col.name, cs) == 0 ||
                m.columnName.compare(col.name, cs) == 0 ||
                (!col.originalName.isEmpty() && m.columnName.compare(col.originalName, cs) == 0)) {
                return &m;
            }
        }
        for (const auto &m : mappings) {
            const QString effTarget = m.effectiveTargetColumnName();
            if (!effTarget.isEmpty() && effTarget.compare(col.name, cs) == 0)
                return &m;
            if (!col.originalName.isEmpty() && m.columnName.compare(col.originalName, cs) == 0)
                return &m;
            if (m.columnName.compare(col.name, cs) == 0)
                return &m;
        }
        return nullptr;
    };

    QSet<QString> pkSet;
    for (const QString &pk : obj.primaryKeyColumns)
        pkSet.insert(caseSensitive ? pk : pk.toCaseFolded());

    QVector<QPair<int, int>> pkColOrderAndPos;
    out.srcOrderDef.withoutRowid = targetDef.withoutRowid;

    for (int i = 0; i < targetDef.columns.size(); ++i) {
        const auto &col = targetDef.columns[i];
        if (!col.generatedExpression.isEmpty())
            continue;
        const ColumnTypeMapping *cm = findMapping(i, col);
        const QString srcColName = (cm && !cm->columnName.trimmed().isEmpty())
                                       ? cm->columnName.trimmed()
                                       : (!col.originalName.trimmed().isEmpty() ? col.originalName.trimmed() : col.name);
        QString dstColName = cm ? cm->effectiveTargetColumnName().trimmed() : col.name;
        if (dstColName.isEmpty())
            dstColName = col.name;

        const int pos = out.transferCols.size();
        TableColumn dstCol = col;
        dstCol.name = dstColName;
        if (cm && !cm->targetType.trimmed().isEmpty())
            dstCol.type = cm->targetType.trimmed();
        out.transferCols.push_back(std::move(dstCol));

        TableColumn srcCol = col;
        srcCol.name = srcColName;
        out.srcOrderDef.columns.push_back(std::move(srcCol));

        out.srcQuotedCols.append(quoteIdentifier(srcColName, sourceKind));
        out.dstQuotedCols.append(quoteIdentifier(dstColName, targetKind));
        out.srcColNames.append(srcColName);
        out.dstColNames.append(dstColName);
        const QString srcType = (cm && !cm->sourceType.trimmed().isEmpty()) ? cm->sourceType.trimmed() : col.type.trimmed();
        const QString dstType = (cm && !cm->targetType.trimmed().isEmpty()) ? cm->targetType.trimmed() : col.type.trimmed();
        out.srcColTypes.append(srcType);
        out.dstColTypes.append(dstType);

        const QString dstKey = caseSensitive ? dstColName : dstColName.toCaseFolded();
        const QString colKey = caseSensitive ? col.name : col.name.toCaseFolded();
        const QString srcKey = caseSensitive ? srcColName : srcColName.toCaseFolded();
        if (col.primaryKey > 0 || pkSet.contains(dstKey) || pkSet.contains(colKey) || pkSet.contains(srcKey)) {
            const int order = col.primaryKey > 0 ? col.primaryKey : (pos + 1);
            pkColOrderAndPos.append({order, pos});
        }
    }

    std::stable_sort(pkColOrderAndPos.begin(), pkColOrderAndPos.end(),
                     [](const auto &a, const auto &b) { return a.first < b.first; });
    for (const auto &pair : pkColOrderAndPos) {
        out.pkColIndices.append(pair.second);
        out.srcPkQuoted.append(out.srcQuotedCols[pair.second]);
        out.dstPkQuoted.append(out.dstQuotedCols[pair.second]);
    }
    return out;
}


QString replaceOutsideStrings(const QString &sql, const QRegularExpression &rx,
                              const std::function<QString(const QRegularExpressionMatch &)> &replacer,
                              bool *changed) {
    QString out;
    out.reserve(sql.size());
    int pos = 0;
    const int len = sql.size();

    auto processSegment = [&](const QString &seg) -> QString {
        if (seg.isEmpty())
            return seg;
        QString result;
        int last = 0;
        auto it = rx.globalMatch(seg);
        while (it.hasNext()) {
            const auto m = it.next();
            const QString rep = replacer(m);
            if (rep != m.captured(0) && changed)
                *changed = true;
            result.append(seg.mid(last, m.capturedStart() - last));
            result.append(rep);
            last = m.capturedEnd();
        }
        result.append(seg.mid(last));
        return result;
    };

    while (pos < len) {
        const int nextQuote = sql.indexOf(QLatin1Char('\''), pos);
        if (nextQuote < 0) {
            out.append(processSegment(sql.mid(pos)));
            break;
        }
        out.append(processSegment(sql.mid(pos, nextQuote - pos)));
        int endQuote = nextQuote + 1;
        while (endQuote < len) {
            if (sql[endQuote] == QLatin1Char('\'')) {
                if (endQuote + 1 < len && sql[endQuote + 1] == QLatin1Char('\''))
                    endQuote += 2;
                else {
                    ++endQuote;
                    break;
                }
            } else {
                ++endQuote;
            }
        }
        out.append(sql.mid(nextQuote, endQuote - nextQuote));
        pos = endQuote;
    }
    return out;
}

/** Reads SQLite objects directly from sqlite_schema / sqlite_master when needed. */
QVector<CatalogNode> loadSqliteMasterNodes(Database &db, const QString &schema, const QString &type,
                                           const QString &nodeKind, const Cancellation &cancel) {
    QVector<CatalogNode> nodes;
    const QString effectiveSchema = schema.trimmed().isEmpty() ? QStringLiteral("main") : schema.trimmed();
    const QString sql = QStringLiteral(
                            "SELECT name, tbl_name, sql FROM %1.sqlite_schema "
                            "WHERE type=%2 AND name NOT LIKE 'sqlite_%' AND sql IS NOT NULL ORDER BY name")
                            .arg(quoteIdentifier(effectiveSchema, K::SQLite), sqlStringLiteral(type, K::SQLite));
    QueryResult res;
    try {
        res = db.execute(sql, {4096, 16 * 1024 * 1024, 1048576}, cancel);
    } catch (const std::exception &) {
        const QString legacySql = QStringLiteral(
                                      "SELECT name, tbl_name, sql FROM %1.sqlite_master "
                                      "WHERE type=%2 AND name NOT LIKE 'sqlite_%' AND sql IS NOT NULL ORDER BY name")
                                      .arg(quoteIdentifier(effectiveSchema, K::SQLite), sqlStringLiteral(type, K::SQLite));
        res = db.execute(legacySql, {4096, 16 * 1024 * 1024, 1048576}, cancel);
    }
    if (res.cancelled || (cancel && cancel->load()))
        return nodes;
    if (!res.error.isEmpty())
        return nodes;
    for (const auto &row : res.rows) {
        const QString name = row.value(0).toString();
        if (name.isEmpty())
            continue;
        CatalogNode node;
        node.kind = nodeKind;
        node.name = name;
        node.object = name;
        node.schema = effectiveSchema;
        node.key = row.value(1).toString();
        node.tableProperties[QStringLiteral("sqliteDdl")] = row.value(2).toString();
        nodes.push_back(std::move(node));
    }
    return nodes;
}

QString readSourceObjectDdl(Database &srcDb, const ConnectionProfile &scopedSrc, const CatalogNode &node,
                            MigrationObjectKind kind, const Cancellation &cancel) {
    if (const QString cachedSqlite = node.tableProperties.value(QStringLiteral("sqliteDdl")).toString();
        !cachedSqlite.trimmed().isEmpty()) {
        return cachedSqlite;
    }
    if (const QString cachedView = node.tableProperties.value(QStringLiteral("sqliteViewDefinition")).toString();
        !cachedView.trimmed().isEmpty()) {
        return cachedView;
    }

    try {
        if (kind == MigrationObjectKind::Sequence) {
            const SourceDefinition def = readSequenceDefinition(srcDb, scopedSrc, node, cancel);
            const QString createDdl = def.sql.trimmed();
            if (!createDdl.isEmpty())
                return createDdl;
            const QString editDdl = sequenceEditSql(def).trimmed();
            if (!editDdl.isEmpty())
                return editDdl;
        }
        if (kind == MigrationObjectKind::Type) {
            const K sk = scopedSrc.driver;
            const QString typeName = node.object.isEmpty() ? node.name : node.object;
            const QString typeSchema = effectiveSchemaName(scopedSrc, node.schema);
            if (sk == K::SQLServer) {
                const QString q = QStringLiteral(
                    "SELECT t.user_type_id, t.is_table_type, TYPE_NAME(t.system_type_id), "
                    "t.max_length, t.precision, t.scale, t.is_nullable "
                    "FROM sys.types t JOIN sys.schemas s ON s.schema_id=t.schema_id "
                    "WHERE t.is_user_defined=1 AND s.name=%1 AND t.name=%2")
                                      .arg(sqlStringLiteral(typeSchema, sk), sqlStringLiteral(typeName, sk));
                const QueryResult r = srcDb.execute(q, {4, 65536, 4096}, cancel);
                if (r.error.isEmpty() && !r.rows.isEmpty()) {
                    const QString userTypeId = r.rows.front().value(0).toString();
                    const bool isTableType = r.rows.front().value(1).toBool();
                    const QString qType = quoteIdentifier(typeSchema, sk) + QLatin1Char('.') + quoteIdentifier(typeName, sk);
                    if (isTableType) {
                        const QString colQuery = QStringLiteral(
                            "SELECT c.name, "
                            "CASE "
                            "  WHEN TYPE_NAME(c.system_type_id) IN (N'decimal',N'numeric') "
                            "    THEN CONCAT(TYPE_NAME(c.system_type_id),N'(',c.precision,N',',c.scale,N')') "
                            "  WHEN TYPE_NAME(c.system_type_id) IN (N'char',N'varchar',N'binary',N'varbinary',N'nchar',N'nvarchar') "
                            "    THEN CONCAT(TYPE_NAME(c.system_type_id),N'(',"
                            "      CASE WHEN c.max_length=-1 THEN N'max' "
                            "           WHEN TYPE_NAME(c.system_type_id) IN (N'nchar',N'nvarchar') THEN CONVERT(nvarchar(6),c.max_length/2) "
                            "           ELSE CONVERT(nvarchar(6),c.max_length) END,N')') "
                            "  WHEN TYPE_NAME(c.system_type_id) IN (N'datetime2',N'datetimeoffset',N'time') "
                            "    THEN CONCAT(TYPE_NAME(c.system_type_id),N'(',c.scale,N')') "
                            "  WHEN TYPE_NAME(c.system_type_id)=N'float' THEN CONCAT(N'float(',c.precision,N')') "
                            "  ELSE TYPE_NAME(c.system_type_id) "
                            "END, c.is_nullable "
                            "FROM sys.table_types tt "
                            "JOIN sys.columns c ON c.object_id=tt.type_table_object_id "
                            "WHERE tt.user_type_id=%1 ORDER BY c.column_id")
                                                     .arg(userTypeId);
                        const QueryResult cr = srcDb.execute(colQuery, {512, 262144, 8192}, cancel);
                        if (cr.error.isEmpty() && !cr.rows.isEmpty()) {
                            QStringList cols;
                            for (const auto &crow : cr.rows) {
                                const QString cn = quoteIdentifier(crow.value(0).toString(), sk);
                                const QString ct = crow.value(1).toString().trimmed();
                                const bool nullable = crow.value(2).toBool();
                                cols.append(QStringLiteral("  %1 %2 %3").arg(cn, ct, nullable ? QStringLiteral("NULL") : QStringLiteral("NOT NULL")));
                            }
                            return QStringLiteral("CREATE TYPE %1 AS TABLE (\n%2\n);")
                                .arg(qType, cols.join(QStringLiteral(",\n")));
                        }
                    } else {
                        QString base = r.rows.front().value(2).toString().trimmed();
                        const QString baseUpper = base.toUpper();
                        const int maxLen = r.rows.front().value(3).toInt();
                        const int prec = r.rows.front().value(4).toInt();
                        const int scale = r.rows.front().value(5).toInt();
                        const bool nullable = r.rows.front().value(6).toBool();
                        if (baseUpper == QLatin1String("DECIMAL") || baseUpper == QLatin1String("NUMERIC"))
                            base += QStringLiteral("(%1,%2)").arg(prec).arg(scale);
                        else if (baseUpper == QLatin1String("NCHAR") || baseUpper == QLatin1String("NVARCHAR"))
                            base += (maxLen == -1) ? QStringLiteral("(max)") : QStringLiteral("(%1)").arg(maxLen / 2);
                        else if (baseUpper == QLatin1String("CHAR") || baseUpper == QLatin1String("VARCHAR") ||
                                 baseUpper == QLatin1String("BINARY") || baseUpper == QLatin1String("VARBINARY"))
                            base += (maxLen == -1) ? QStringLiteral("(max)") : QStringLiteral("(%1)").arg(maxLen);
                        return QStringLiteral("CREATE TYPE %1 FROM %2 %3;")
                            .arg(qType, base, nullable ? QStringLiteral("NULL") : QStringLiteral("NOT NULL"));
                    }
                }
            } else if (isPostgresFamily(sk)) {
                const QString qType = quoteIdentifier(typeSchema, sk) + QLatin1Char('.') + quoteIdentifier(typeName, sk);
                const QString infoQ = QStringLiteral(
                    "SELECT t.oid, t.typtype, t.typrelid FROM pg_catalog.pg_type t "
                    "JOIN pg_catalog.pg_namespace n ON n.oid=t.typnamespace "
                    "WHERE n.nspname=%1 AND t.typname=%2")
                                          .arg(sqlStringLiteral(typeSchema, sk), sqlStringLiteral(typeName, sk));
                const QueryResult ir = srcDb.execute(infoQ, {4, 65536, 4096}, cancel);
                if (ir.error.isEmpty() && !ir.rows.isEmpty()) {
                    const QString oid = ir.rows.front().value(0).toString();
                    const QString typtype = ir.rows.front().value(1).toString();
                    const QString typrelid = ir.rows.front().value(2).toString();
                    if (typtype == QLatin1String("e")) {
                        const QueryResult er = srcDb.execute(
                            QStringLiteral("SELECT enumlabel FROM pg_catalog.pg_enum WHERE enumtypid=%1 ORDER BY enumsortorder").arg(oid),
                            {1024, 65536, 4096}, cancel);
                        if (er.error.isEmpty() && !er.rows.isEmpty()) {
                            QStringList labels;
                            for (const auto &lrow : er.rows)
                                labels.append(sqlStringLiteral(lrow.value(0).toString(), sk));
                            return QStringLiteral("CREATE TYPE %1 AS ENUM (%2);")
                                .arg(qType, labels.join(QStringLiteral(", ")));
                        }
                    } else if (typtype == QLatin1String("c") && !typrelid.isEmpty() && typrelid != QLatin1String("0")) {
                        const QueryResult ar = srcDb.execute(
                            QStringLiteral("SELECT a.attname, pg_catalog.format_type(a.atttypid, a.atttypmod) "
                                           "FROM pg_catalog.pg_attribute a WHERE a.attrelid=%1 AND a.attnum>0 AND NOT a.attisdropped ORDER BY a.attnum")
                                .arg(typrelid),
                            {512, 65536, 4096}, cancel);
                        if (ar.error.isEmpty() && !ar.rows.isEmpty()) {
                            QStringList attrs;
                            for (const auto &arow : ar.rows)
                                attrs.append(QStringLiteral("  %1 %2").arg(quoteIdentifier(arow.value(0).toString(), sk), arow.value(1).toString()));
                            return QStringLiteral("CREATE TYPE %1 AS (\n%2\n);")
                                .arg(qType, attrs.join(QStringLiteral(",\n")));
                        }
                    }
                }
            } else if (isOracleFamily(sk) || sk == K::Dameng || sk == K::YashanDb) {
                const QString ddlQ = (sk == K::Dameng) ? damengTypeDefinitionSql(sqlStringLiteral(typeSchema, sk), sqlStringLiteral(typeName, sk))
                                                       : QStringLiteral("SELECT DBMS_METADATA.GET_DDL('TYPE', %1, %2) FROM dual").arg(sqlStringLiteral(typeName.toUpper(), sk), sqlStringLiteral(typeSchema.toUpper(), sk));
                try {
                    const QueryResult dr = srcDb.execute(ddlQ, {sk == K::Dameng ? 512 : 4, 262144, 8192}, cancel);
                    if (dr.error.isEmpty() && !dr.rows.isEmpty()) {
                        QStringList parts; for (const auto &r : dr.rows) if (!r.value(0).toString().isEmpty()) parts.append(r.value(0).toString());
                        const QString resDdl = parts.join(QLatin1Char('\n')).trimmed();
                        if (!resDdl.isEmpty()) return resDdl;
                    }
                } catch (const std::exception &) {}
            }
        }
        if (kind == MigrationObjectKind::Package) {
            const QString script = packageScript(srcDb, scopedSrc, node, cancel).trimmed();
            if (!script.isEmpty())
                return script;
        }
        if (kind == MigrationObjectKind::Trigger) {
            const SourceDefinition def = readTriggerDefinition(srcDb, scopedSrc, node, cancel);
            if (!def.sql.trimmed().isEmpty())
                return def.sql.trimmed();
        }
        if (kind == MigrationObjectKind::Function || kind == MigrationObjectKind::Procedure) {
            const SourceDefinition def = readRoutineDefinition(srcDb, scopedSrc, node, cancel);
            if (!def.sql.trimmed().isEmpty())
                return def.sql.trimmed();
        }
        if (kind == MigrationObjectKind::View || kind == MigrationObjectKind::MaterializedView) {
            const SourceDefinition def = readSourceDefinition(srcDb, scopedSrc, node, cancel);
            if (!def.sql.trimmed().isEmpty())
                return def.sql.trimmed();
        }
    } catch (const std::exception &) {
        if (cancel && cancel->load())
            throw;
    }

    // Generic fallback via definitionSql
    try {
        const QString defQuery = definitionSql(scopedSrc, node);
        if (!defQuery.trimmed().isEmpty()) {
            const QueryResult res = srcDb.execute(defQuery, {8, 4 * 1024 * 1024, 1048576}, cancel);
            if (res.error.isEmpty() && !res.rows.isEmpty()) {
                for (int c = 0; c < res.columns.size(); ++c) {
                    const QString col = res.columns[c].toLower();
                    if (col.startsWith(QStringLiteral("create ")) || col == QLatin1String("sql") ||
                        col == QLatin1String("definition") || col == QLatin1String("sql original statement")) {
                        const QString val = res.rows.front().value(c).toString().trimmed();
                        if (!val.isEmpty())
                            return val;
                    }
                }
                const QString firstVal = res.rows.front().value(0).toString().trimmed();
                if (!firstVal.isEmpty())
                    return firstVal;
            }
        }
    } catch (const std::exception &) {
        if (cancel && cancel->load())
            throw;
    }

    return {};
}


QString buildDropObjectSql(const ConnectionProfile &scopedDst, MigrationObjectKind kind,
                           const QString &schema, const QString &name) {
    const K k = scopedDst.driver;
    const QString effSchema = effectiveSchemaName(scopedDst, schema);
    QString qualified;
    if (isSqliteFamily(k)) {
        qualified = (effSchema.isEmpty() || effSchema == QLatin1String("main"))
                        ? quoteIdentifier(name, k)
                        : quoteIdentifier(effSchema, k) + QLatin1Char('.') + quoteIdentifier(name, k);
    } else if (effSchema.isEmpty()) {
        qualified = quoteIdentifier(name, k);
    } else {
        qualified = quoteIdentifier(effSchema, k) + QLatin1Char('.') + quoteIdentifier(name, k);
    }

    const bool supportsIfExists = !isOracleFamily(k) && k != K::Firebird && k != K::Db2;
    const QString ifExists = supportsIfExists ? QStringLiteral("IF EXISTS ") : QString{};
    const QString cascade = isPostgresFamily(k) ? QStringLiteral(" CASCADE") : QString{};
    const QString typeDropSuffix = (isOracleFamily(k) || k == K::Dameng || k == K::YashanDb || k == K::OceanBaseOracle)
                                       ? QStringLiteral(" FORCE")
                                       : cascade;

    if (kind == MigrationObjectKind::Table) return QStringLiteral("DROP TABLE ") + ifExists + qualified + cascade;
    if (kind == MigrationObjectKind::View) return QStringLiteral("DROP VIEW ") + ifExists + qualified + cascade;
    if (kind == MigrationObjectKind::MaterializedView) {
        if (isSqliteFamily(k) || isMySqlFamily(k))
            return QStringLiteral("DROP VIEW ") + ifExists + qualified;
        return QStringLiteral("DROP MATERIALIZED VIEW ") + ifExists + qualified + cascade;
    }
    if (kind == MigrationObjectKind::Function) return QStringLiteral("DROP FUNCTION ") + ifExists + qualified + cascade;
    if (kind == MigrationObjectKind::Procedure) return QStringLiteral("DROP PROCEDURE ") + ifExists + qualified + cascade;
    if (kind == MigrationObjectKind::Trigger) return isPostgresFamily(k) ? QString{} : (QStringLiteral("DROP TRIGGER ") + ifExists + qualified);
    if (kind == MigrationObjectKind::Sequence)
        return migration_caps::capabilitiesFor(k).supportsNativeSequences ? (QStringLiteral("DROP SEQUENCE ") + ifExists + qualified + cascade) : QString{};
    if (kind == MigrationObjectKind::Type) return QStringLiteral("DROP TYPE ") + ifExists + qualified + typeDropSuffix;
    if (kind == MigrationObjectKind::Package)
        return migration_caps::capabilitiesFor(k).supportsPackages ? (QStringLiteral("DROP PACKAGE ") + ifExists + qualified) : QString{};
    if (kind == MigrationObjectKind::DbLink) return QStringLiteral("DROP DATABASE LINK ") + quoteIdentifier(name, k);
    if (kind == MigrationObjectKind::Index) return QStringLiteral("DROP INDEX ") + ifExists + qualified;
    return {};
}

QString rewriteObjectNameInDdl(const QString &ddl, MigrationObjectKind kind, const QString &oldName,
                               const QString &newName, DatabaseKind targetKind) {
    if (oldName.compare(newName, Qt::CaseSensitive) == 0 || newName.trimmed().isEmpty())
        return ddl;
    static constexpr struct { MigrationObjectKind kind; const char *pattern; } kKindWords[] = {
        {MigrationObjectKind::Table, "TABLE"},
        {MigrationObjectKind::View, "VIEW"},
        {MigrationObjectKind::MaterializedView, "MATERIALIZED\\s+VIEW"},
        {MigrationObjectKind::Function, "FUNCTION"},
        {MigrationObjectKind::Procedure, "PROCEDURE"},
        {MigrationObjectKind::Trigger, "TRIGGER"},
        {MigrationObjectKind::Sequence, "SEQUENCE"},
        {MigrationObjectKind::Type, "TYPE"},
        {MigrationObjectKind::Package, "PACKAGE(?:\\s+BODY)?"},
        {MigrationObjectKind::DbLink, "(?:PUBLIC\\s+)?DATABASE\\s+LINK"},
        {MigrationObjectKind::Index, "(?:UNIQUE\\s+)?INDEX"},
    };
    QString kindWord = QStringLiteral("TABLE");
    for (int i = 0; i < int(sizeof(kKindWords) / sizeof(kKindWords[0])); ++i) {
        if (kKindWords[i].kind == kind) {
            kindWord = QString::fromLatin1(kKindWords[i].pattern);
            break;
        }
    }
    const QString escapedOld = QRegularExpression::escape(oldName);
    const QRegularExpression rx(
        QStringLiteral("^(\\s*CREATE\\s+(?:OR\\s+REPLACE\\s+)?(?:TEMP(?:ORARY)?\\s+)?") + kindWord +
            QStringLiteral("\\s+(?:IF\\s+NOT\\s+EXISTS\\s+)?(?:(?:[`\"\\[]?[^`\"\\[\\].\\s]+[`\"\\]]?\\.)?)?)") +
            QStringLiteral("(\"") + escapedOld + QStringLiteral("\"|`") + escapedOld + QStringLiteral("`|\\[") +
            escapedOld + QStringLiteral("\\]|\\b") + escapedOld + QStringLiteral("\\b(?=[\\s(;]|$))"),
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::MultilineOption);
    QString out = ddl;
    QVector<QRegularExpressionMatch> matches;
    for (auto it = rx.globalMatch(out); it.hasNext();)
        matches.push_back(it.next());
    const QString quotedNew = quoteIdentifier(newName, targetKind);
    for (int i = matches.size() - 1; i >= 0; --i)
        out.replace(matches[i].capturedStart(2), matches[i].capturedLength(2), quotedNew);
    if (kind == MigrationObjectKind::Type) {
        const QString escapedRow = QRegularExpression::escape(oldName + QStringLiteral("_ROW"));
        const QRegularExpression rowRx(
            QStringLiteral("(\"") + escapedRow + QStringLiteral("\"|`") + escapedRow + QStringLiteral("`|\\[") +
                escapedRow + QStringLiteral("\\]|\\b") + escapedRow + QStringLiteral("\\b(?=[\\s(.;]|$))"),
            QRegularExpression::CaseInsensitiveOption);
        out = replaceOutsideStrings(out, rowRx, [&](const QRegularExpressionMatch &) {
            return quoteIdentifier(newName + QStringLiteral("_ROW"), targetKind);
        });
    }
    return out;
}

QStringList renderPlannedTableObjects(const ConnectionProfile &target, TableDefinition def) {
    def.objects.erase(std::remove_if(def.objects.begin(), def.objects.end(),
        [](const auto &item) { return !item.migrationIssue.isEmpty(); }), def.objects.end());
    return tableObjectCreates(target, {}, def);
}

bool hasExecutableSqlTokens(const QString &ddl, DatabaseKind targetKind) {
    const QString trimmed = ddl.trimmed();
    if (trimmed.isEmpty())
        return false;
    try {
        const auto bytes = trimmed.toUtf8();
        const auto lexed = sql::lex({bytes.constData(), size_t(bytes.size())}, scriptDialect(targetKind));
        for (const auto &tok : lexed.tokens) {
            if (tok.kind == sql::TokenKind::Comment)
                continue;
            if (tok.kind == sql::TokenKind::Symbol && tok.end > tok.begin) {
                const QByteArray sym = bytes.mid(static_cast<int>(tok.begin), static_cast<int>(tok.end - tok.begin));
                if (sym.trimmed() == ";")
                    continue;
            }
            return true;
        }
        return false;
    } catch (const std::exception &) {
        const QStringList lines = trimmed.split(QLatin1Char('\n'));
        for (const QString &rawLine : lines) {
            const QString line = rawLine.trimmed();
            if (!line.isEmpty() && !line.startsWith(QLatin1String("--")))
                return true;
        }
        return false;
    }
}

QStringList splitExecutableStatementsImpl(const QString &ddl, MigrationObjectKind kind, DatabaseKind targetKind) {
    const QString trimmed = ddl.trimmed();
    if (trimmed.isEmpty() || !hasExecutableSqlTokens(trimmed, targetKind))
        return {};

    // For Oracle/Dameng scripts, split on standalone SQL*Plus '/' lines (even if indented) outside strings/comments.
    QStringList blocks;
    if (isOracleFamily(targetKind) || targetKind == K::Dameng) {
        QString cleaned = trimmed;
        cleaned.remove(QRegularExpression(QStringLiteral("(?m)^[ \\t]*/[ \\t]*\\r?\\n?")));
        if (cleaned.trimmed().isEmpty())
            return {};
        const QStringList rawLines = trimmed.split(QLatin1Char('\n'));
        QString acc;
        bool inBlockComment = false;
        bool inSingleQuote = false;
        for (const QString &rawLine : rawLines) {
            if (!inBlockComment && !inSingleQuote && rawLine.trimmed() == QLatin1String("/")) {
                if (!acc.trimmed().isEmpty())
                    blocks.append(acc.trimmed());
                acc.clear();
                continue;
            }
            const int n = rawLine.size();
            for (int i = 0; i < n; ++i) {
                const QChar c = rawLine.at(i);
                const QChar nxt = (i + 1 < n) ? rawLine.at(i + 1) : QChar();
                if (inBlockComment) {
                    if (c == QLatin1Char('*') && nxt == QLatin1Char('/')) {
                        inBlockComment = false;
                        ++i;
                    }
                    continue;
                }
                if (inSingleQuote) {
                    if (c == QLatin1Char('\'') && nxt == QLatin1Char('\'')) {
                        ++i;
                    } else if (c == QLatin1Char('\'')) {
                        inSingleQuote = false;
                    }
                    continue;
                }
                if (c == QLatin1Char('-') && nxt == QLatin1Char('-'))
                    break;
                if (c == QLatin1Char('/') && nxt == QLatin1Char('*')) {
                    inBlockComment = true;
                    ++i;
                    continue;
                }
                if (c == QLatin1Char('\''))
                    inSingleQuote = true;
            }
            if (!acc.isEmpty())
                acc.append(QLatin1Char('\n'));
            acc.append(rawLine);
        }
        if (!acc.trimmed().isEmpty())
            blocks.append(acc.trimmed());
    } else {
        blocks.append(trimmed);
    }

    const bool isRoutine = (kind == MigrationObjectKind::Function || kind == MigrationObjectKind::Procedure ||
                            kind == MigrationObjectKind::Trigger || kind == MigrationObjectKind::Package);
    QStringList allStmts;
    const sql::Dialect dialect = scriptDialect(targetKind);
    for (const QString &block : blocks) {
        if (block.trimmed().isEmpty() || !hasExecutableSqlTokens(block, targetKind))
            continue;
        if ((kind == MigrationObjectKind::Sequence || kind == MigrationObjectKind::Package) && migration_seq::trySplitMixedMySqlScript(block, targetKind, allStmts)) continue;
        bool splitOk = false;
        try {
            const std::string utf8 = block.toStdString();
            const auto spans = sql::splitStatements(utf8, dialect);
            if (!spans.empty()) {
                for (const auto &sp : spans) {
                    const auto sv = sql::statementSource(utf8, sp, dialect);
                    QString s = QString::fromUtf8(sv.data(), static_cast<int>(sv.size())).trimmed();
                    const bool keepCompoundSemicolon =
                        sp.compound || targetKind == K::SQLServer ||
                        (isRoutine && s.endsWith(QStringLiteral("END;"), Qt::CaseInsensitive));
                    if (s.endsWith(QLatin1Char(';')) && !keepCompoundSemicolon)
                        s.chop(1);
                    s = s.trimmed();
                    if (!s.isEmpty() && hasExecutableSqlTokens(s, targetKind))
                        allStmts.append(std::move(s));
                }
                splitOk = true;
            }
        } catch (const std::exception &) {
        }
        if (!splitOk) allStmts.append(block.trimmed());
    }
    if (allStmts.isEmpty() && !isRoutine)
        return {};
    return allStmts.isEmpty() ? QStringList{trimmed} : allStmts;
}

MigrationPhase phaseForStatement(MigrationObjectKind kind, const QString &stmt) {
    if (kind == MigrationObjectKind::Function || kind == MigrationObjectKind::Procedure ||
        kind == MigrationObjectKind::Package || kind == MigrationObjectKind::Trigger) {
        return MigrationPhase::RoutineCompile;
    }
    const QString upper = stmt.trimmed().left(96).toUpper();
    if (upper.startsWith(QStringLiteral("CREATE INDEX")) || upper.startsWith(QStringLiteral("CREATE UNIQUE INDEX")) ||
        upper.startsWith(QStringLiteral("CREATE BITMAP INDEX")) || upper.startsWith(QStringLiteral("CREATE GLOBAL INDEX")) ||
        upper.startsWith(QStringLiteral("CREATE CONTEXT INDEX"))) {
        return MigrationPhase::IndexCreate;
    }
    if (upper.startsWith(QStringLiteral("ALTER TABLE")) &&
        (upper.contains(QStringLiteral("ADD CONSTRAINT")) || upper.contains(QStringLiteral("ADD PRIMARY KEY")) ||
         upper.contains(QStringLiteral("ADD FOREIGN KEY")) || upper.contains(QStringLiteral("ADD UNIQUE")) ||
         upper.contains(QStringLiteral("ADD CHECK")))) {
        return MigrationPhase::ConstraintAdd;
    }
    return MigrationPhase::SchemaCreate;
}

std::optional<int> findColumnLengthOverride(const ColumnLengthPolicy &policy,
                                            const QString &tableColKey,
                                            bool caseSensitive) {
    const QString trimmed = tableColKey.trimmed();
    if (trimmed.isEmpty() || policy.perColumnLengthOverrides.isEmpty())
        return std::nullopt;
    const auto exact = policy.perColumnLengthOverrides.constFind(trimmed);
    if (exact != policy.perColumnLengthOverrides.cend() && exact.value() > 0)
        return exact.value();
    if (!caseSensitive) {
        for (auto it = policy.perColumnLengthOverrides.cbegin(); it != policy.perColumnLengthOverrides.cend(); ++it) {
            if (it.value() > 0 && it.key().compare(trimmed, Qt::CaseInsensitive) == 0)
                return it.value();
        }
    }
    const int firstDot = trimmed.indexOf(QLatin1Char('.'));
    const int lastDot = trimmed.lastIndexOf(QLatin1Char('.'));
    if (firstDot >= 0 && lastDot > firstDot) {
        const QString shortKey = trimmed.mid(firstDot + 1);
        const auto exactShort = policy.perColumnLengthOverrides.constFind(shortKey);
        if (exactShort != policy.perColumnLengthOverrides.cend() && exactShort.value() > 0)
            return exactShort.value();
        if (!caseSensitive) {
            for (auto it = policy.perColumnLengthOverrides.cbegin(); it != policy.perColumnLengthOverrides.cend(); ++it) {
                if (it.value() > 0 && it.key().compare(shortKey, Qt::CaseInsensitive) == 0)
                    return it.value();
            }
        }
    }
    return std::nullopt;
}

int engineMaxInlineVarchar(DatabaseKind targetKind, bool isNational) {
    if (isOracleFamily(targetKind) || targetKind == K::Dameng)
        return 4000;
    if (isMySqlFamily(targetKind))
        return 16383;
    if (targetKind == K::SQLServer)
        return isNational ? 4000 : 8000;
    if (targetKind == K::Db2)
        return 32672;
    return 10000000;
}

QString targetLargeTextType(DatabaseKind targetKind) {
    if (isMySqlFamily(targetKind))
        return QStringLiteral("LONGTEXT");
    if (targetKind == K::SQLServer)
        return QStringLiteral("NVARCHAR(MAX)");
    if (isOracleFamily(targetKind) || targetKind == K::Dameng || targetKind == K::Db2)
        return QStringLiteral("CLOB");
    return QStringLiteral("TEXT");
}

QString resolveBaseMappedTypeForPolicy(const ColumnTypeMapping &cm, const TableColumn &col, DatabaseKind targetKind) {
    if (col.autoIncrement && isSqliteFamily(targetKind))
        return QStringLiteral("INTEGER");
    const QString src = cm.sourceType.trimmed();
    if (!src.isEmpty()) {
        const QString tgtUpper = cm.targetType.trimmed().toUpper();
        if (src.toUpper().startsWith(QStringLiteral("NUMBER")) &&
            (tgtUpper == QLatin1String("SMALLINT") || tgtUpper == QLatin1String("INTEGER") ||
             tgtUpper == QLatin1String("INT") || tgtUpper == QLatin1String("BIGINT") ||
             tgtUpper == QLatin1String("BOOLEAN") || tgtUpper == QLatin1String("BOOL"))) {
            const QString oraMapped = mapColumnTypeBetweenDialects(src, K::Oracle, targetKind);
            if (!oraMapped.isEmpty())
                return oraMapped;
        }
        const QString mapped = mapColumnTypeBetweenDialects(src, K::Unknown, targetKind);
        if (!mapped.isEmpty())
            return mapped;
    }
    if (!cm.targetType.trimmed().isEmpty())
        return cm.targetType.trimmed();
    return col.type.trimmed();
}

QString fallbackSplitObjectSql(const ConnectionProfile &target, const TableDefinition &def, const TableObject &obj) {
    return formatSplitConstraintFallbackSql(target, def, obj);
}

QString renderSourceIndexFallbackSql(const ConnectionProfile &source, const TableDefinition &def, const TableObject &obj) {
    if (obj.kind != TableObjectKind::Index || obj.constraint)
        return {};
    if (!obj.sql.trimmed().isEmpty())
        return obj.sql.trimmed();
    const QString idxName = quoteIdentifier(obj.name.trimmed(), source.driver);
    const QString qualTable = tableQualifiedName(source, def.node);
    if (idxName.isEmpty() || qualTable.isEmpty())
        return {};

    const QString upperMethod = obj.method.trimmed().toUpper();
    if (upperMethod.contains(QLatin1String("COLUMNSTORE"))) {
        if (upperMethod.contains(QLatin1String("NONCLUSTERED"))) {
            const QStringList cols = !obj.columns.isEmpty() ? obj.columns : obj.referenceColumns;
            const QString colExpr = !obj.expression.trimmed().isEmpty()
                                        ? obj.expression.trimmed()
                                        : formatIdentifierList(cols, source.driver);
            return colExpr.isEmpty()
                       ? QStringLiteral("CREATE NONCLUSTERED COLUMNSTORE INDEX %1 ON %2").arg(idxName, qualTable)
                       : QStringLiteral("CREATE NONCLUSTERED COLUMNSTORE INDEX %1 ON %2 (%3)")
                             .arg(idxName, qualTable, colExpr);
        }
        return QStringLiteral("CREATE CLUSTERED COLUMNSTORE INDEX %1 ON %2").arg(idxName, qualTable);
    }

    const QString keyExpr = !obj.expression.trimmed().isEmpty()
                                ? obj.expression.trimmed()
                                : formatIdentifierList(obj.columns, source.driver);
    if (keyExpr.isEmpty())
        return {};

    QString clusterClause;
    if (source.driver == K::SQLServer) {
        if (upperMethod == QLatin1String("CLUSTERED"))
            clusterClause = QStringLiteral("CLUSTERED ");
        else if (upperMethod == QLatin1String("NONCLUSTERED"))
            clusterClause = QStringLiteral("NONCLUSTERED ");
    }

    QString sql = QStringLiteral("CREATE %1%2INDEX %3 ON %4 (%5)")
                      .arg(obj.unique ? QStringLiteral("UNIQUE ") : QString{},
                           clusterClause,
                           idxName,
                           qualTable,
                           keyExpr);
    if (!obj.referenceColumns.isEmpty()) {
        sql += QStringLiteral(" INCLUDE (%1)").arg(formatIdentifierList(obj.referenceColumns, source.driver));
    }
    if (!obj.predicate.trimmed().isEmpty()) {
        sql += QStringLiteral(" WHERE %1").arg(obj.predicate.trimmed());
    }
    return sql;
}


} // namespace migration_detail

using namespace quesail::migration_detail;

QStringList splitExecutableStatements(const QString &ddl, MigrationObjectKind kind, DatabaseKind targetKind) {
    return splitExecutableStatementsImpl(ddl, kind, targetKind);
}


QString identifierCasePolicyKey(IdentifierCasePolicy policy) {
    switch (policy) {
    case IdentifierCasePolicy::TargetDefault: return QStringLiteral("target_default");
    case IdentifierCasePolicy::Preserve: return QStringLiteral("preserve");
    case IdentifierCasePolicy::LowerCase: return QStringLiteral("lower");
    case IdentifierCasePolicy::UpperCase: return QStringLiteral("upper");
    }
    return QStringLiteral("target_default");
}

QString identifierCasePolicyLabel(IdentifierCasePolicy policy) {
    switch (policy) {
    case IdentifierCasePolicy::TargetDefault: return quesail::trText(QStringLiteral("目标库默认"));
    case IdentifierCasePolicy::Preserve: return quesail::trText(QStringLiteral("保持源大小写"));
    case IdentifierCasePolicy::LowerCase: return quesail::trText(QStringLiteral("全部小写"));
    case IdentifierCasePolicy::UpperCase: return quesail::trText(QStringLiteral("全部大写"));
    }
    return quesail::trText(QStringLiteral("目标库默认"));
}

IdentifierCasePolicy identifierCasePolicyFromKey(const QString &key) {
    const QString k = key.trimmed().toLower();
    if (k == QLatin1String("target_default") || k == QLatin1String("targetdefault"))
        return IdentifierCasePolicy::TargetDefault;
    if (k == QLatin1String("lower") || k == QLatin1String("lowercase") || k == QLatin1String("lower_case"))
        return IdentifierCasePolicy::LowerCase;
    if (k == QLatin1String("upper") || k == QLatin1String("uppercase") || k == QLatin1String("upper_case"))
        return IdentifierCasePolicy::UpperCase;
    return IdentifierCasePolicy::Preserve;
}

QString transformIdentifierCase(const QString &identifier, IdentifierCasePolicy policy, DatabaseKind targetKind) {
    if (identifier.isEmpty())
        return identifier;
    IdentifierCasePolicy effective = policy;
    if (effective == IdentifierCasePolicy::TargetDefault) {
        if (isPostgresFamily(targetKind))
            effective = IdentifierCasePolicy::LowerCase;
        else if (isOracleFamily(targetKind) || targetKind == K::Dameng || targetKind == K::Db2)
            effective = IdentifierCasePolicy::UpperCase;
        else
            effective = IdentifierCasePolicy::Preserve;
    }
    switch (effective) {
    case IdentifierCasePolicy::LowerCase:
        return identifier.toLower();
    case IdentifierCasePolicy::UpperCase:
        return identifier.toUpper();
    case IdentifierCasePolicy::Preserve:
    case IdentifierCasePolicy::TargetDefault:
        return identifier;
    }
    return identifier;
}

QString rewriteSchemaAndDatabaseReferences(const QString &ddl,
                                           const QStringList &sourceQualifiers,
                                           const QString &targetQualifier,
                                           DatabaseKind sourceKind,
                                           DatabaseKind targetKind,
                                           bool caseSensitive) {
    if (ddl.isEmpty())
        return ddl;

    const Qt::CaseSensitivity cs = caseSensitive ? Qt::CaseSensitive : Qt::CaseInsensitive;
    QStringList cleanQuals;
    for (const QString &q : sourceQualifiers) {
        const QString t = q.trimmed();
        if (!t.isEmpty() && !cleanQuals.contains(t))
            cleanQuals.append(t);
    }

    const QString trimmedTarget = targetQualifier.trimmed();
    const bool stripQualifier = trimmedTarget.isEmpty() ||
                                (isSqliteFamily(targetKind) &&
                                 trimmedTarget.compare(QStringLiteral("main"), Qt::CaseInsensitive) == 0);
    const QString targetPrefix = stripQualifier
                                     ? QString{}
                                     : (quoteIdentifier(trimmedTarget, targetKind) + QLatin1Char('.'));

    bool hasDifferentTarget = (sourceKind != targetKind);
    if (!hasDifferentTarget) {
        for (const QString &q : cleanQuals) {
            if (q.compare(trimmedTarget, cs) != 0) {
                hasDifferentTarget = true;
                break;
            }
        }
    }
    if (cleanQuals.isEmpty() && !hasDifferentTarget)
        return ddl;

    auto formatTargetIdent = [&](const SqlIdentToken &tok) -> QString {
        return tok.wasQuoted ? quoteIdentifier(tok.unquoted, targetKind) : tok.raw;
    };

    auto skipSpaces = [&](int p, bool includeNewlines = true) -> int {
        const int len = ddl.size();
        while (p < len && ddl[p].isSpace() &&
               (includeNewlines || (ddl[p] != QLatin1Char('\n') && ddl[p] != QLatin1Char('\r')))) {
            ++p;
        }
        return p;
    };

    auto isObjectContextWord = [](const QString &upperWord) -> bool {
        static const QSet<QString> ctxWords = {
            QStringLiteral("TABLE"),    QStringLiteral("VIEW"),       QStringLiteral("INDEX"),
            QStringLiteral("TRIGGER"),  QStringLiteral("FUNCTION"),   QStringLiteral("PROCEDURE"),
            QStringLiteral("SEQUENCE"), QStringLiteral("TYPE"),       QStringLiteral("PACKAGE"),
            QStringLiteral("FROM"),     QStringLiteral("JOIN"),       QStringLiteral("INTO"),
            QStringLiteral("UPDATE"),   QStringLiteral("REFERENCES"), QStringLiteral("TRUNCATE"),
            QStringLiteral("EXEC"),     QStringLiteral("EXECUTE"),    QStringLiteral("CALL"),
            QStringLiteral("EXISTS"),   QStringLiteral("ONLY"),       QStringLiteral("REPLACE")};
        return ctxWords.contains(upperWord);
    };

    auto isWellKnownSchema = [](const QString &name) -> bool {
        return name.compare(QStringLiteral("dbo"), Qt::CaseInsensitive) == 0 ||
               name.compare(QStringLiteral("public"), Qt::CaseInsensitive) == 0 ||
               name.compare(QStringLiteral("main"), Qt::CaseInsensitive) == 0 ||
               name.compare(QStringLiteral("sys"), Qt::CaseInsensitive) == 0;
    };

    QString out;
    out.reserve(ddl.size() + 32);
    const int len = ddl.size();
    bool atStatementStart = true;
    QString lastWordUpper;

    for (int i = 0; i < len; ++i) {
        const QChar ch = ddl[i];

        // 1. Preserve single-quoted string literals verbatim.
        if (ch == QLatin1Char('\'')) {
            out.append(ch);
            ++i;
            while (i < len) {
                out.append(ddl[i]);
                if (ddl[i] == QLatin1Char('\'')) {
                    if (i + 1 < len && ddl[i + 1] == QLatin1Char('\'')) {
                        out.append(ddl[++i]);
                    } else {
                        break;
                    }
                } else if (isMySqlFamily(sourceKind) && ddl[i] == QLatin1Char('\\') && i + 1 < len) {
                    out.append(ddl[++i]);
                }
                ++i;
            }
            atStatementStart = false;
            lastWordUpper.clear();
            continue;
        }

        // 2. Preserve line comments verbatim.
        if (ch == QLatin1Char('-') && i + 1 < len && ddl[i + 1] == QLatin1Char('-')) {
            while (i < len && ddl[i] != QLatin1Char('\n'))
                out.append(ddl[i++]);
            if (i < len)
                out.append(ddl[i]);
            continue;
        }

        // 3. Preserve block comments verbatim.
        if (ch == QLatin1Char('/') && i + 1 < len && ddl[i + 1] == QLatin1Char('*')) {
            out.append(QStringLiteral("/*"));
            i += 2;
            while (i < len) {
                if (ddl[i] == QLatin1Char('*') && i + 1 < len && ddl[i + 1] == QLatin1Char('/')) {
                    out.append(QStringLiteral("*/"));
                    ++i;
                    break;
                }
                out.append(ddl[i++]);
            }
            continue;
        }

        // 4. Preserve whitespace.
        if (ch.isSpace()) {
            out.append(ch);
            continue;
        }

        // 5. Semicolon resets statement boundary.
        if (ch == QLatin1Char(';')) {
            out.append(ch);
            atStatementStart = true;
            lastWordUpper.clear();
            continue;
        }

        // 6. Strip or rewrite USE <srcDb>; when at statement start.
        if (atStatementStart && i + 3 < len &&
            ddl.mid(i, 3).compare(QStringLiteral("USE"), Qt::CaseInsensitive) == 0 &&
            ddl[i + 3].isSpace()) {
            const int dbStart = skipSpaces(i + 3, false);
            int dbEnd = dbStart;
            SqlIdentToken dbTok;
            if (parseSqlIdentAt(ddl, dbStart, dbEnd, dbTok)) {
                const int afterDb = skipSpaces(dbEnd, false);
                const bool hasSemi = (afterDb < len && ddl[afterDb] == QLatin1Char(';'));
                const bool matchesSrc = matchesAnyQualifier(dbTok.unquoted, cleanQuals, cs);
                if (matchesSrc || (sourceKind != targetKind && !cleanQuals.isEmpty())) {
                    if ((!isMySqlFamily(targetKind) && targetKind != K::SQLServer) || stripQualifier) {
                        int skipEnd = hasSemi ? (afterDb + 1) : afterDb;
                        skipEnd = skipSpaces(skipEnd, false);
                        if (skipEnd < len && ddl[skipEnd] == QLatin1Char('\r'))
                            ++skipEnd;
                        if (skipEnd < len && ddl[skipEnd] == QLatin1Char('\n'))
                            ++skipEnd;
                        i = skipEnd - 1;
                        atStatementStart = true;
                        lastWordUpper.clear();
                        continue;
                    }
                    out.append(QStringLiteral("USE "));
                    out.append(quoteIdentifier(trimmedTarget, targetKind));
                    if (hasSemi)
                        out.append(QLatin1Char(';'));
                    i = (hasSemi ? (afterDb + 1) : dbEnd) - 1;
                    atStatementStart = hasSemi;
                    lastWordUpper.clear();
                    continue;
                }
            }
        }

        // 7. Strip MySQL DEFINER=... clauses when source != target.
        if (hasDifferentTarget && i + 7 <= len &&
            ddl.mid(i, 7).compare(QStringLiteral("DEFINER"), Qt::CaseInsensitive) == 0 &&
            (i == 0 || !isSqlIdentChar(ddl[i - 1])) &&
            (i + 7 == len || ddl[i + 7].isSpace() || ddl[i + 7] == QLatin1Char('='))) {
            int j = skipSpaces(i + 7, false);
            if (j < len && ddl[j] == QLatin1Char('=')) {
                j = skipSpaces(j + 1, false);
                auto consumePrincipalPart = [&](int pos) -> int {
                    if (pos >= len)
                        return pos;
                    const QChar q = ddl[pos];
                    if (q == QLatin1Char('\'') || q == QLatin1Char('`') || q == QLatin1Char('"')) {
                        int p = pos + 1;
                        while (p < len) {
                            if (ddl[p] == q) {
                                if (p + 1 < len && ddl[p + 1] == q) {
                                    p += 2;
                                    continue;
                                }
                                return p + 1;
                            }
                            ++p;
                        }
                        return p;
                    }
                    int p = pos;
                    while (p < len && !ddl[p].isSpace() && ddl[p] != QLatin1Char('@') &&
                           ddl[p] != QLatin1Char('(') && ddl[p] != QLatin1Char(';')) {
                        ++p;
                    }
                    return p;
                };
                j = consumePrincipalPart(j);
                const int afterUser = skipSpaces(j, false);
                if (afterUser < len && ddl[afterUser] == QLatin1Char('@')) {
                    j = skipSpaces(afterUser + 1, false);
                    j = consumePrincipalPart(j);
                } else if (afterUser < len && ddl[afterUser] == QLatin1Char('(')) {
                    const int closeParen = ddl.indexOf(QLatin1Char(')'), afterUser + 1);
                    if (closeParen > afterUser)
                        j = closeParen + 1;
                }
                j = skipSpaces(j, false);
                i = j - 1;
                continue;
            }
        }

        // 8. Parse identifier chain p1[.p2[.p3]].
        int end1 = i;
        SqlIdentToken p1;
        if (parseSqlIdentAt(ddl, i, end1, p1)) {
            const int dot1 = skipSpaces(end1);
            if (dot1 < len && ddl[dot1] == QLatin1Char('.')) {
                const int start2 = skipSpaces(dot1 + 1);
                int end2 = start2;
                SqlIdentToken p2;
                if (parseSqlIdentAt(ddl, start2, end2, p2)) {
                    const int dot2 = skipSpaces(end2);
                    if (dot2 < len && ddl[dot2] == QLatin1Char('.')) {
                        const int start3 = skipSpaces(dot2 + 1);
                        int end3 = start3;
                        SqlIdentToken p3;
                        if (parseSqlIdentAt(ddl, start3, end3, p3)) {
                            const bool m1 = matchesAnyQualifier(p1.unquoted, cleanQuals, cs);
                            const bool m2 = matchesAnyQualifier(p2.unquoted, cleanQuals, cs);
                            if (!m1 && !m2) {
                                if (sourceKind != targetKind && (p1.wasQuoted || p2.wasQuoted || p3.wasQuoted)) {
                                    out.append(formatTargetIdent(p1));
                                    out.append(QLatin1Char('.'));
                                    out.append(formatTargetIdent(p2));
                                    out.append(QLatin1Char('.'));
                                    out.append(formatTargetIdent(p3));
                                } else {
                                    out.append(ddl.mid(i, end3 - i));
                                }
                            } else if (m2 || (m1 && (isWellKnownSchema(p2.unquoted) || isObjectContextWord(lastWordUpper)))) {
                                out.append(targetPrefix);
                                out.append(formatTargetIdent(p3));
                            } else {
                                out.append(targetPrefix);
                                out.append(formatTargetIdent(p2));
                                out.append(QLatin1Char('.'));
                                out.append(formatTargetIdent(p3));
                            }
                            lastWordUpper.clear();
                            atStatementStart = false;
                            i = end3 - 1;
                            continue;
                        }
                    }

                    // 2-part chain p1.p2
                    if (matchesAnyQualifier(p1.unquoted, cleanQuals, cs)) {
                        out.append(targetPrefix);
                        out.append(formatTargetIdent(p2));
                    } else if (sourceKind != targetKind && (p1.wasQuoted || p2.wasQuoted)) {
                        out.append(formatTargetIdent(p1));
                        out.append(QLatin1Char('.'));
                        out.append(formatTargetIdent(p2));
                    } else {
                        out.append(ddl.mid(i, end2 - i));
                    }
                    lastWordUpper.clear();
                    atStatementStart = false;
                    i = end2 - 1;
                    continue;
                }
            }

            // Single identifier
            if (sourceKind != targetKind && p1.wasQuoted)
                out.append(formatTargetIdent(p1));
            else
                out.append(ddl.mid(i, end1 - i));
            lastWordUpper = p1.wasQuoted ? QString{} : p1.unquoted.toUpper();
            atStatementStart = false;
            i = end1 - 1;
            continue;
        }

        // 9. Any other symbol/digit
        out.append(ch);
        atStatementStart = false;
        if (ch != QLatin1Char(','))
            lastWordUpper.clear();
    }

    return out;
}

static QString foldDamengDdlIdentifiers(const QString &ddl, const QString &schema,
                                        IdentifierCasePolicy casePolicy) {
    if (casePolicy == IdentifierCasePolicy::Preserve)
        return ddl;
    const auto bytes = ddl.toUtf8();
    const auto lexed = sql::lex({bytes.constData(), size_t(bytes.size())}, scriptDialect(K::Dameng));
    QByteArray result;
    qsizetype start = 0;
    for (size_t i = 0; i < lexed.tokens.size(); ++i) {
        const auto &token = lexed.tokens[i];
        if (token.kind != sql::TokenKind::Identifier || bytes.at(token.begin) != '"')
            continue;
        const int pos = static_cast<int>(token.begin);
        const int length = static_cast<int>(token.end - token.begin);
        QString ident = QString::fromUtf8(bytes.constData() + pos + 1, length - 2);
        ident.replace(QStringLiteral("\"\""), QStringLiteral("\""));
        if (!schema.isEmpty() && ident.compare(schema, Qt::CaseInsensitive) == 0 &&
            i + 1 < lexed.tokens.size() && bytes.at(lexed.tokens[i + 1].begin) == '.') {
            result.append(bytes.constData() + start, pos - start);
            result.append(quoteIdentifier(schema, K::Dameng).toUtf8());
            start = pos + length;
            continue;
        }
        result.append(bytes.constData() + start, pos - start);
        result.append(quoteIdentifier(transformIdentifierCase(ident, casePolicy, K::Dameng), K::Dameng).toUtf8());
        start = pos + length;
    }
    result.append(bytes.constData() + start, bytes.size() - start);
    return QString::fromUtf8(result);
}

static bool needsQuotingForTargetCase(const QString &ident, DatabaseKind targetKind) {
    if (ident.isEmpty())
        return false;
    if (isOracleFamily(targetKind) || targetKind == K::Dameng || targetKind == K::Db2)
        return ident != ident.toUpper();
    if (isPostgresFamily(targetKind))
        return ident != ident.toLower();
    return false;
}

static bool isCommonSqlKeywordUpper(const QString &upperWord) {
    static const QSet<QString> kw = {
        QStringLiteral("SELECT"), QStringLiteral("FROM"), QStringLiteral("WHERE"), QStringLiteral("ORDER"), QStringLiteral("BY"), QStringLiteral("GROUP"), QStringLiteral("HAVING"), QStringLiteral("TOP"),
        QStringLiteral("AS"), QStringLiteral("IS"), QStringLiteral("IN"), QStringLiteral("OUT"), QStringLiteral("INOUT"), QStringLiteral("DEFAULT"), QStringLiteral("BEGIN"), QStringLiteral("END"),
        QStringLiteral("DECLARE"), QStringLiteral("RETURN"), QStringLiteral("RETURNS"), QStringLiteral("IF"), QStringLiteral("THEN"), QStringLiteral("ELSE"), QStringLiteral("ELSIF"), QStringLiteral("ELSEIF"),
        QStringLiteral("LOOP"), QStringLiteral("FOR"), QStringLiteral("WHILE"), QStringLiteral("NULL"), QStringLiteral("NOT"), QStringLiteral("AND"), QStringLiteral("OR"), QStringLiteral("ASC"),
        QStringLiteral("DESC"), QStringLiteral("LIMIT"), QStringLiteral("OFFSET"), QStringLiteral("FETCH"), QStringLiteral("FIRST"), QStringLiteral("NEXT"), QStringLiteral("ROW"), QStringLiteral("ROWS"),
        QStringLiteral("ONLY"), QStringLiteral("INTO"), QStringLiteral("VALUES"), QStringLiteral("SET"), QStringLiteral("INSERT"), QStringLiteral("UPDATE"), QStringLiteral("DELETE"), QStringLiteral("MERGE"),
        QStringLiteral("CREATE"), QStringLiteral("REPLACE"), QStringLiteral("ALTER"), QStringLiteral("DROP"), QStringLiteral("PROCEDURE"), QStringLiteral("PROC"), QStringLiteral("FUNCTION"), QStringLiteral("TRIGGER"),
        QStringLiteral("VIEW"), QStringLiteral("MATERIALIZED"), QStringLiteral("TABLE"), QStringLiteral("INDEX"), QStringLiteral("SEQUENCE"), QStringLiteral("TYPE"), QStringLiteral("PACKAGE"), QStringLiteral("BODY"),
        QStringLiteral("OBJECT"), QStringLiteral("RECORD"), QStringLiteral("INT"), QStringLiteral("INTEGER"), QStringLiteral("BIGINT"), QStringLiteral("SMALLINT"), QStringLiteral("DECIMAL"), QStringLiteral("NUMERIC"),
        QStringLiteral("NUMBER"), QStringLiteral("FLOAT"), QStringLiteral("DOUBLE"), QStringLiteral("VARCHAR"), QStringLiteral("VARCHAR2"), QStringLiteral("NVARCHAR"), QStringLiteral("NVARCHAR2"), QStringLiteral("CHAR"),
        QStringLiteral("NCHAR"), QStringLiteral("TEXT"), QStringLiteral("CLOB"), QStringLiteral("NCLOB"), QStringLiteral("BLOB"), QStringLiteral("DATE"), QStringLiteral("DATETIME"), QStringLiteral("DATETIME2"),
        QStringLiteral("TIMESTAMP"), QStringLiteral("BIT"), QStringLiteral("BOOLEAN"), QStringLiteral("BOOL"), QStringLiteral("ON"), QStringLiteral("AFTER"), QStringLiteral("BEFORE"), QStringLiteral("INSTEAD"),
        QStringLiteral("OF"), QStringLiteral("EACH"), QStringLiteral("STATEMENT"), QStringLiteral("PRIMARY"), QStringLiteral("KEY"), QStringLiteral("FOREIGN"), QStringLiteral("REFERENCES"), QStringLiteral("CHECK"),
        QStringLiteral("UNIQUE"), QStringLiteral("CONSTRAINT"), QStringLiteral("JOIN"), QStringLiteral("INNER"), QStringLiteral("LEFT"), QStringLiteral("RIGHT"), QStringLiteral("FULL"), QStringLiteral("CROSS"),
        QStringLiteral("OUTER"), QStringLiteral("UNION"), QStringLiteral("ALL"), QStringLiteral("DISTINCT"), QStringLiteral("EXISTS"), QStringLiteral("BETWEEN"), QStringLiteral("LIKE"), QStringLiteral("ILIKE"),
        QStringLiteral("CASE"), QStringLiteral("WHEN"), QStringLiteral("CAST"), QStringLiteral("CONVERT"), QStringLiteral("COALESCE"), QStringLiteral("NVL"), QStringLiteral("COUNT"), QStringLiteral("SUM"),
        QStringLiteral("AVG"), QStringLiteral("MIN"), QStringLiteral("MAX"), QStringLiteral("OVER"), QStringLiteral("PARTITION"), QStringLiteral("WITH"), QStringLiteral("IDENTITY"), QStringLiteral("COMMIT"),
        QStringLiteral("ROLLBACK"), QStringLiteral("SAVEPOINT"), QStringLiteral("EXCEPTION"), QStringLiteral("RAISE"), QStringLiteral("PRAGMA"), QStringLiteral("NOCOUNT"), QStringLiteral("NOCACHE"), QStringLiteral("NOCYCLE"),
        QStringLiteral("CYCLE"), QStringLiteral("CACHE"), QStringLiteral("START"), QStringLiteral("INCREMENT"), QStringLiteral("MINVALUE"), QStringLiteral("MAXVALUE"), QStringLiteral("CURRENT_TIMESTAMP"), QStringLiteral("SYSDATE"),
        QStringLiteral("SYSTIMESTAMP"), QStringLiteral("DUAL"), QStringLiteral("NEW"), QStringLiteral("OLD"), QStringLiteral("NEXTVAL"), QStringLiteral("CURRVAL"), QStringLiteral("USING"), QStringLiteral("OPEN"),
        QStringLiteral("CLOSE"), QStringLiteral("CURSOR"), QStringLiteral("BULK"), QStringLiteral("COLLECT"), QStringLiteral("FORALL"), QStringLiteral("EXIT"), QStringLiteral("CONTINUE"), QStringLiteral("GOTO"),
        QStringLiteral("READONLY"), QStringLiteral("OUTPUT"), QStringLiteral("EXEC"), QStringLiteral("EXECUTE"), QStringLiteral("CALL"), QStringLiteral("GRANT"), QStringLiteral("TRUE"), QStringLiteral("FALSE"),
        QStringLiteral("ROWNUM"), QStringLiteral("ROWID"), QStringLiteral("LEVEL")};
    return kw.contains(upperWord);
}

static QString unquoteSqlTokenLocal(const QString &raw) {
    int endPos = 0;
    SqlIdentToken tok;
    return parseSqlIdentAt(raw.trimmed(), 0, endPos, tok) ? tok.unquoted : raw.trimmed();
}

static QString alignBodyIdentifiersToTargetCase(const QString &ddl,
                                                DatabaseKind targetKind,
                                                const QString &effTargetSchema,
                                                const QHash<QString, QString> &objectTargetNameMap,
                                                const QHash<QString, QString> &columnTargetNameMap,
                                                IdentifierCasePolicy casePolicy) {
    if (ddl.trimmed().isEmpty())
        return ddl;
    const bool upperFoldTarget = isOracleFamily(targetKind) || targetKind == K::Dameng || targetKind == K::Db2;
    const bool lowerFoldTarget = isPostgresFamily(targetKind);
    if (!upperFoldTarget && !lowerFoldTarget)
        return ddl;

    // Collect declared parameter and local variable identifiers so we never quote them as table columns.
    QSet<QString> localSymbols;
    {
        static const QRegularExpression paramBlockRx(
            QStringLiteral("^\\s*CREATE\\s+(?:OR\\s+(?:REPLACE|ALTER)\\s+)?(?:PROCEDURE|PROC|FUNCTION)\\s+"
                           "(?:[^(\\s]+)\\s*\\(([\\s\\S]*?)\\)\\s*(?:RETURN\\b|\\bAS\\b|\\bIS\\b|\\bBEGIN\\b)"),
            QRegularExpression::CaseInsensitiveOption);
        if (const auto pm = paramBlockRx.match(ddl); pm.hasMatch()) {
            const QStringList items = pm.captured(1).split(QLatin1Char(','));
            for (const QString &item : items) {
                const auto m = QRegularExpression(QStringLiteral("^\\s*([`\"\\[]?[A-Za-z_][A-Za-z0-9_$#]*[`\"\\]]?)"))
                                   .match(item);
                if (m.hasMatch())
                    localSymbols.insert(unquoteSqlTokenLocal(m.captured(1)).toCaseFolded());
            }
        }
        static const QRegularExpression declVarRx(
            QStringLiteral("\\bDECLARE\\b([\\s\\S]*?)\\bBEGIN\\b"),
            QRegularExpression::CaseInsensitiveOption);
        if (const auto dm = declVarRx.match(ddl); dm.hasMatch()) {
            const QStringList items = dm.captured(1).split(QLatin1Char(';'));
            for (const QString &item : items) {
                const auto m = QRegularExpression(QStringLiteral("^\\s*([`\"\\[]?[A-Za-z_][A-Za-z0-9_$#]*[`\"\\]]?)"))
                                   .match(item);
                if (m.hasMatch())
                    localSymbols.insert(unquoteSqlTokenLocal(m.captured(1)).toCaseFolded());
            }
        }
    }

    const QByteArray bytes = ddl.toUtf8();
    const auto lexed = sql::lex({bytes.constData(), size_t(bytes.size())}, scriptDialect(targetKind));
    if (lexed.tokens.empty())
        return ddl;

    QVector<size_t> codeIndices;
    codeIndices.reserve(lexed.tokens.size());
    for (size_t idx = 0; idx < lexed.tokens.size(); ++idx) {
        if (lexed.tokens[idx].kind != sql::TokenKind::Comment)
            codeIndices.push_back(idx);
    }
    if (codeIndices.isEmpty())
        return ddl;

    auto tokenSlice = [&](size_t idx) -> QString {
        const auto &tk = lexed.tokens[idx];
        return QString::fromUtf8(bytes.constData() + tk.begin, static_cast<int>(tk.end - tk.begin));
    };
    auto isIdentOrWord = [&](size_t idx) -> bool {
        const auto k = lexed.tokens[idx].kind;
        return k == sql::TokenKind::Word || k == sql::TokenKind::Identifier;
    };
    auto decodeIdent = [&](size_t idx) -> QString {
        return unquoteSqlTokenLocal(tokenSlice(idx));
    };
    auto isSymbolChar = [&](size_t idx, QLatin1Char ch) -> bool {
        return lexed.tokens[idx].kind == sql::TokenKind::Symbol && tokenSlice(idx) == QString(ch);
    };

    struct ReplacementSpan {
        qsizetype begin = 0;
        qsizetype end = 0;
        QString replacement;
    };
    QVector<ReplacementSpan> replacements;

    const int nCode = codeIndices.size();
    for (int ci = 0; ci < nCode; ++ci) {
        const size_t tIdx = codeIndices[ci];
        if (!isIdentOrWord(tIdx))
            continue;

        const QString ident = decodeIdent(tIdx);
        const QString fold = ident.toCaseFolded();
        const QString upperWord = ident.toUpper();
        const bool wasQuoted = (lexed.tokens[tIdx].kind == sql::TokenKind::Identifier);

        // 1. Check schema.object pair (or table_alias.col)
        if (ci + 2 < nCode && isSymbolChar(codeIndices[ci + 1], QLatin1Char('.')) && isIdentOrWord(codeIndices[ci + 2])) {
            const size_t objTIdx = codeIndices[ci + 2];
            const QString childIdent = decodeIdent(objTIdx);
            const QString childFold = childIdent.toCaseFolded();
            const bool childQuoted = (lexed.tokens[objTIdx].kind == sql::TokenKind::Identifier);

            if (!effTargetSchema.trimmed().isEmpty() && ident.compare(effTargetSchema.trimmed(), Qt::CaseInsensitive) == 0) {
                // Schema qualifier + target object
                const QString qSchema = quoteIdentifier(effTargetSchema.trimmed(), targetKind);
                if (tokenSlice(tIdx) != qSchema) {
                    replacements.push_back({static_cast<qsizetype>(lexed.tokens[tIdx].begin),
                                            static_cast<qsizetype>(lexed.tokens[tIdx].end),
                                            qSchema});
                }
                const QString mappedObj = childFold.startsWith(QLatin1String("_quesail_")) ? childIdent
                                              : (objectTargetNameMap.contains(childFold) ? objectTargetNameMap.value(childFold) : transformIdentifierCase(childIdent, casePolicy, targetKind));
                const QString qObj = quoteIdentifier(mappedObj, targetKind);
                if (tokenSlice(objTIdx) != qObj) {
                    replacements.push_back({static_cast<qsizetype>(lexed.tokens[objTIdx].begin),
                                            static_cast<qsizetype>(lexed.tokens[objTIdx].end),
                                            qObj});
                }
                ci += 2;
                continue;
            }
            if (columnTargetNameMap.contains(childFold)) {
                const QString mappedCol = columnTargetNameMap.value(childFold);
                if (childQuoted || needsQuotingForTargetCase(mappedCol, targetKind)) {
                    const QString qCol = quoteIdentifier(mappedCol, targetKind);
                    if (tokenSlice(objTIdx) != qCol) {
                        replacements.push_back({static_cast<qsizetype>(lexed.tokens[objTIdx].begin),
                                                static_cast<qsizetype>(lexed.tokens[objTIdx].end),
                                                qCol});
                    }
                }
            }
            ci += 2;
            continue;
        }

        // Skip dot suffixes already handled, bind prefixes (:param), or SQL Server @params
        if (ci > 0 && (isSymbolChar(codeIndices[ci - 1], QLatin1Char('.')) ||
                       isSymbolChar(codeIndices[ci - 1], QLatin1Char(':')) ||
                       isSymbolChar(codeIndices[ci - 1], QLatin1Char('@')))) {
            continue;
        }

        // 2. Unqualified object after FROM / JOIN / INTO / UPDATE / REFERENCES / VIEW / TABLE / PROCEDURE / FUNCTION / TRIGGER
        if (ci > 0 && !wasQuoted && isIdentOrWord(codeIndices[ci - 1])) {
            const QString prevUpper = decodeIdent(codeIndices[ci - 1]).toUpper();
            if ((prevUpper == QLatin1String("FROM") || prevUpper == QLatin1String("JOIN") ||
                 prevUpper == QLatin1String("INTO") || prevUpper == QLatin1String("UPDATE") ||
                 prevUpper == QLatin1String("REFERENCES") || prevUpper == QLatin1String("TABLE") ||
                 prevUpper == QLatin1String("VIEW") || prevUpper == QLatin1String("PROCEDURE") ||
                 prevUpper == QLatin1String("FUNCTION") || prevUpper == QLatin1String("TRIGGER")) &&
                objectTargetNameMap.contains(fold)) {
                const QString mappedObj = objectTargetNameMap.value(fold);
                if (needsQuotingForTargetCase(mappedObj, targetKind) || casePolicy != IdentifierCasePolicy::Preserve) {
                    const QString qObj = quoteIdentifier(mappedObj, targetKind);
                    if (tokenSlice(tIdx) != qObj) {
                        replacements.push_back({static_cast<qsizetype>(lexed.tokens[tIdx].begin),
                                                static_cast<qsizetype>(lexed.tokens[tIdx].end),
                                                qObj});
                    }
                }
                continue;
            }
        }

        // 3. Column / view projection identifier references
        const bool nextIsCallParen = (ci + 1 < nCode && isSymbolChar(codeIndices[ci + 1], QLatin1Char('(')));
        if (!nextIsCallParen && !localSymbols.contains(fold) &&
            (wasQuoted || !isCommonSqlKeywordUpper(upperWord)) &&
            columnTargetNameMap.contains(fold)) {
            const QString mappedCol = columnTargetNameMap.value(fold);
            if (wasQuoted || needsQuotingForTargetCase(mappedCol, targetKind)) {
                const QString qCol = quoteIdentifier(mappedCol, targetKind);
                if (tokenSlice(tIdx) != qCol) {
                    replacements.push_back({static_cast<qsizetype>(lexed.tokens[tIdx].begin),
                                            static_cast<qsizetype>(lexed.tokens[tIdx].end),
                                            qCol});
                }
            }
        }
    }

    if (replacements.isEmpty())
        return ddl;

    QByteArray out;
    out.reserve(bytes.size() + replacements.size() * 4);
    qsizetype cursor = 0;
    for (const auto &rep : replacements) {
        if (rep.begin < cursor || rep.end > bytes.size())
            continue;
        out.append(bytes.constData() + cursor, rep.begin - cursor);
        out.append(rep.replacement.toUtf8());
        cursor = rep.end;
    }
    out.append(bytes.constData() + cursor, bytes.size() - cursor);
    return QString::fromUtf8(out);
}

void populateTableSubObjects(const ConnectionProfile &source,
                             const ConnectionProfile &target,
                             MigrationObjectPlan &tableObj,
                             const QStringList &srcQualifiers,
                             const QString &targetSchema,
                             bool caseSensitive,
                             const TableDefinition *sourceDefOpt);

static QString computeAlignedObjectTargetName(const MigrationObjectPlan &obj,
                                              ObjectConflictPolicy objectConflict,
                                              IdentifierCasePolicy casePolicy,
                                              DatabaseKind targetDriver) {
    QString baseTarget = obj.targetName.trimmed();
    QString renameSuffix;
    if (objectConflict == ObjectConflictPolicy::Rename) {
        static const QRegularExpression migratedSuffixRx(
            QStringLiteral("(_migrated(?:_\\d+)?)$"),
            QRegularExpression::CaseInsensitiveOption);
        const auto sm = migratedSuffixRx.match(baseTarget);
        if (sm.hasMatch()) {
            renameSuffix = sm.captured(1).toLower();
            baseTarget.chop(sm.captured(1).size());
        } else {
            renameSuffix = QStringLiteral("_migrated");
        }
    }
    if (baseTarget.isEmpty() || baseTarget.compare(obj.name, Qt::CaseInsensitive) == 0)
        baseTarget = obj.name;
    return transformIdentifierCase(baseTarget, casePolicy, targetDriver) + renameSuffix;
}

static void collectViewAliasesForAlignment(const MigrationObjectPlan &obj,
                                           IdentifierCasePolicy casePolicy,
                                           DatabaseKind targetDriver,
                                           QHash<QString, QString> &globalColumnTargetNameMap) {
    if (obj.kind != MigrationObjectKind::View && obj.kind != MigrationObjectKind::MaterializedView)
        return;
    static const QRegularExpression viewAliasRx(
        QStringLiteral("\\bAS\\s+(?:(?:\"([^\"]+)\")|(?:\\[([^\\]]+)\\])|(?:`([^`]+)`)|([A-Za-z_][A-Za-z0-9_$#]*)\\b)"),
        QRegularExpression::CaseInsensitiveOption);
    const QString viewSrc = obj.sourceDdl.isEmpty() ? obj.convertedDdl : obj.sourceDdl;
    auto vm = viewAliasRx.globalMatch(viewSrc);
    while (vm.hasNext()) {
        const auto m = vm.next();
        QString alias;
        for (int g = 1; g <= 4; ++g) {
            if (!m.captured(g).isEmpty()) {
                alias = m.captured(g);
                break;
            }
        }
        const QString upperAlias = alias.toUpper();
        if (!alias.isEmpty() && upperAlias != QLatin1String("SELECT") &&
            upperAlias != QLatin1String("WITH") && !isCommonSqlKeywordUpper(upperAlias)) {
            const QString tgtAlias = transformIdentifierCase(alias, casePolicy, targetDriver);
            globalColumnTargetNameMap.insert(alias.toCaseFolded(), tgtAlias);
        }
    }
}

static QStringList buildAlignmentSourceQualifiers(const ConnectionProfile &source,
                                                const MigrationTaskPlan &plan,
                                                const QString &objectSchema) {
    QStringList srcQuals = collectSourceQualifiers(source, plan.sourceSchemas);
    const QString srcDb = plan.sourceDatabase.trimmed().isEmpty() ? source.database.trimmed() : plan.sourceDatabase.trimmed();
    if (!isSqliteFamily(source.driver) && !srcDb.isEmpty() && !srcQuals.contains(srcDb))
        srcQuals.append(srcDb);
    if (!objectSchema.trimmed().isEmpty() && !srcQuals.contains(objectSchema.trimmed()))
        srcQuals.append(objectSchema.trimmed());
    return srcQuals;
}

static void registerKnownMigratedObject(const MigrationObjectPlan &obj, const QString &tgt, KnownMigratedObjects &known) {
    if (obj.kind == MigrationObjectKind::Table || obj.kind == MigrationObjectKind::View || obj.kind == MigrationObjectKind::MaterializedView) {
        known.exactRelations.insert(obj.name, tgt); known.exactRelations.insert(tgt, tgt);
        known.foldedRelations.insert(obj.name.toCaseFolded(), tgt); known.foldedRelations.insert(tgt.toCaseFolded(), tgt);
    } else if (obj.kind == MigrationObjectKind::Sequence) {
        known.exactSequences.insert(obj.name, tgt); known.exactSequences.insert(tgt, tgt);
        known.foldedSequences.insert(obj.name.toCaseFolded(), tgt); known.foldedSequences.insert(tgt.toCaseFolded(), tgt);
    }
}

static void rewriteNonTableObjectWithPolicy(const ConnectionProfile &source,
                                          const ConnectionProfile &target,
                                          const QString &effTargetSchema,
                                          const QStringList &objQuals,
                                          IdentifierCasePolicy casePolicy,
                                          bool caseSensitiveMatching,
                                          const QHash<QString, QString> &objectTargetNameMap,
                                          const QHash<QString, QString> &globalColumnTargetNameMap,
                                          const KnownMigratedObjects &known,
                                          const migration_proc::ProceduralConversionContext *procCtx,
                                          MigrationObjectPlan &obj) {
    if (obj.manuallyEdited)
        return;
    if (obj.kind == MigrationObjectKind::View || obj.kind == MigrationObjectKind::MaterializedView)
        obj.semanticAudit = assessViewSemantics(obj.sourceDdl, source.driver, target.driver);
    if (!obj.aiPreConverted &&
        (source.driver != target.driver || obj.convertedDdl.trimmed().isEmpty()) &&
        !obj.sourceDdl.trimmed().isEmpty()) {
        obj.convertedDdl = convertObjectDdlWithContext(obj.sourceDdl, obj.kind, source.driver, target.driver,
                                                       procCtx, obj.conversionNotes, obj.conversionStatus);
    }
    obj.convertedDdl = rewriteSchemaAndDatabaseReferences(
        obj.convertedDdl, objQuals, effTargetSchema,
        source.driver, target.driver, caseSensitiveMatching);
    if ((obj.kind == MigrationObjectKind::Sequence && procCtx && procCtx->emulateSequencesWithTable && !migration_caps::capabilitiesFor(target.driver).supportsNativeSequences) ||
        (obj.kind == MigrationObjectKind::Package && !migration_caps::capabilitiesFor(target.driver).supportsPackages))
        return;
    obj.convertedDdl = qualifyUnqualifiedCreateObjectHeader(
        obj.convertedDdl, obj.kind, effTargetSchema, target.driver);
    if (obj.targetName.compare(obj.name, Qt::CaseSensitive) != 0) {
        obj.convertedDdl = rewriteObjectNameInDdl(
            obj.convertedDdl, obj.kind, obj.name, obj.targetName, target.driver);
    }
    obj.convertedDdl = rewriteNonTableBodyKnownReferences(
        obj.convertedDdl, obj.kind, effTargetSchema, objQuals,
        source.driver, target.driver, caseSensitiveMatching, known);
    if (source.driver != target.driver) {
        obj.convertedDdl = alignBodyIdentifiersToTargetCase(
            obj.convertedDdl, target.driver, effTargetSchema,
            objectTargetNameMap, globalColumnTargetNameMap, casePolicy);
    }
    if (target.driver == K::Dameng && source.driver != target.driver)
        obj.convertedDdl = foldDamengDdlIdentifiers(obj.convertedDdl, effTargetSchema, casePolicy);
}

void alignSingleObjectIdentifierCaseAndSchema(const ConnectionProfile &source,
                                              const ConnectionProfile &target,
                                              const MigrationTaskPlan &contextPlan,
                                              MigrationObjectPlan &obj) {
    const IdentifierCasePolicy casePolicy = contextPlan.identifierCasePolicy;
    const bool caseSensitiveMatching = contextPlan.caseSensitiveMatching;
    const QString effTargetSchema = effectiveSchemaName(target, contextPlan.targetSchema);

    QHash<QString, QString> objectTargetNameMap;
    QHash<QString, QString> globalColumnTargetNameMap;
    KnownMigratedObjects knownObjects;

    for (const auto &ctxObj : contextPlan.objects) {
        const QString tgt = computeAlignedObjectTargetName(ctxObj, contextPlan.objectConflict, casePolicy, target.driver);
        objectTargetNameMap.insert(ctxObj.name.toCaseFolded(), tgt);
        objectTargetNameMap.insert(tgt.toCaseFolded(), tgt);
        registerKnownMigratedObject(ctxObj, tgt, knownObjects);
        collectViewAliasesForAlignment(ctxObj, casePolicy, target.driver, globalColumnTargetNameMap);
        if (ctxObj.kind != MigrationObjectKind::Table)
            continue;
        const auto &tp = ctxObj.tablePlan;
        for (int i = 0; i < tp.targetDefinition.columns.size(); ++i) {
            const auto &col = tp.targetDefinition.columns[i];
            QString srcColName = col.originalName.trimmed().isEmpty() ? col.name : col.originalName.trimmed();
            if (i < tp.columnMappings.size() && !tp.columnMappings[i].columnName.trimmed().isEmpty())
                srcColName = tp.columnMappings[i].columnName.trimmed();
            QString baseCol = srcColName;
            if (i < tp.columnMappings.size() && !tp.columnMappings[i].targetColumnName.trimmed().isEmpty() &&
                tp.columnMappings[i].targetColumnName.compare(srcColName, Qt::CaseInsensitive) != 0) {
                baseCol = tp.columnMappings[i].targetColumnName.trimmed();
            } else if (col.name.compare(srcColName, Qt::CaseInsensitive) != 0) {
                baseCol = col.name;
            }
            const QString nextColName = transformIdentifierCase(baseCol, casePolicy, target.driver);
            globalColumnTargetNameMap.insert(srcColName.toCaseFolded(), nextColName);
            globalColumnTargetNameMap.insert(col.name.toCaseFolded(), nextColName);
        }
    }

    obj.targetName = computeAlignedObjectTargetName(obj, contextPlan.objectConflict, casePolicy, target.driver);
    objectTargetNameMap.insert(obj.name.toCaseFolded(), obj.targetName);
    objectTargetNameMap.insert(obj.targetName.toCaseFolded(), obj.targetName);
    registerKnownMigratedObject(obj, obj.targetName, knownObjects);
    collectViewAliasesForAlignment(obj, casePolicy, target.driver, globalColumnTargetNameMap);

    const QStringList objQuals = buildAlignmentSourceQualifiers(source, contextPlan, obj.schema);
    if (obj.kind != MigrationObjectKind::Table) {
        const auto procCtx = migration_proc::buildProceduralConversionContext(contextPlan, source.driver);
        rewriteNonTableObjectWithPolicy(source, target, effTargetSchema, objQuals, casePolicy,
                                        caseSensitiveMatching, objectTargetNameMap,
                                        globalColumnTargetNameMap, knownObjects, &procCtx, obj);
    } else if (!obj.manuallyEdited) {
        obj.convertedDdl = rewriteSchemaAndDatabaseReferences(
            obj.convertedDdl, objQuals, effTargetSchema,
            source.driver, target.driver, caseSensitiveMatching);
        obj.convertedDdl = rewriteObjectNameInDdl(
            obj.convertedDdl, obj.kind, obj.name, obj.targetName, target.driver);
    }
}

void applyIdentifierCaseAndSchemaPolicy(const ConnectionProfile &source,
                                        const ConnectionProfile &target,
                                        MigrationTaskPlan &plan,
                                        IdentifierCasePolicy casePolicy,
                                        bool caseSensitiveMatching) {
    plan.identifierCasePolicy = casePolicy;
    plan.caseSensitiveMatching = caseSensitiveMatching;
    if (plan.sourceDatabase.trimmed().isEmpty())
        plan.sourceDatabase = source.database;
    if (plan.targetDatabase.trimmed().isEmpty())
        plan.targetDatabase = target.database;

    const Qt::CaseSensitivity cs = caseSensitiveMatching ? Qt::CaseSensitive : Qt::CaseInsensitive;
    auto keyFor = [&](const QString &name) {
        return caseSensitiveMatching ? name : name.toCaseFolded();
    };

    const QString effTargetSchema = effectiveSchemaName(target, plan.targetSchema);
    const ConnectionProfile scopedDst = scopedProfileForSchema(target, effTargetSchema);
    QStringList srcQuals = collectSourceQualifiers(source, plan.sourceSchemas);
    if (!isSqliteFamily(source.driver) && !plan.sourceDatabase.trimmed().isEmpty() &&
        !srcQuals.contains(plan.sourceDatabase.trimmed())) {
        srcQuals.append(plan.sourceDatabase.trimmed());
    }

    // Pass 1: Update targetName and column names across all objects, collecting table/column rename maps for FKs and bodies.
    QHash<QString, QString> tableNameMap;
    QHash<QString, QString> exactTableNameMap;
    QHash<QString, QString> objectTargetNameMap;
    QHash<QString, QString> globalColumnTargetNameMap;
    QHash<QString, QHash<QString, QString>> tableColMaps;
    QHash<QString, QHash<QString, QString>> exactTableColMaps;
    QHash<const MigrationObjectPlan *, QHash<QString, QString>> ownExactColMaps;
    QHash<const MigrationObjectPlan *, QHash<QString, QString>> ownFoldedColMaps;
    QHash<const MigrationObjectPlan *, QHash<QString, QString>> previousColumnMaps;
    KnownMigratedObjects knownObjects;
    QHash<QString, QSet<QString>> seenFkNamesBySchema, seenIdxNamesBySchema;

    for (auto &obj : plan.objects) {
        obj.targetName = computeAlignedObjectTargetName(obj, plan.objectConflict, casePolicy, target.driver);
        objectTargetNameMap.insert(obj.name.toCaseFolded(), obj.targetName);
        objectTargetNameMap.insert(obj.targetName.toCaseFolded(), obj.targetName);
        registerKnownMigratedObject(obj, obj.targetName, knownObjects);
        collectViewAliasesForAlignment(obj, casePolicy, target.driver, globalColumnTargetNameMap);

        if (obj.kind != MigrationObjectKind::Table)
            continue;

        auto &tp = obj.tablePlan;
        migration_qrw::seedSchemaIndexNamespace(effTargetSchema, obj.targetName, seenIdxNamesBySchema);
        tp.targetTable.kind = QStringLiteral("table");
        tp.targetTable.object = tp.targetTable.name = obj.targetName;
        if (isMySqlFamily(target.driver)) {
            tp.targetTable.database = effTargetSchema;
            tp.targetTable.schema.clear();
        } else {
            tp.targetTable.database = scopedDst.database;
            tp.targetTable.schema = effTargetSchema;
        }
        tp.targetDefinition.node = tp.targetTable;

        if (!tp.targetDefinition.primaryKeyName.trimmed().isEmpty()) {
            tp.targetDefinition.primaryKeyName =
                transformIdentifierCase(tp.targetDefinition.primaryKeyName, casePolicy, target.driver);
        }

        if (tp.columnMappings.size() != tp.targetDefinition.columns.size() &&
            !tp.targetDefinition.columns.isEmpty()) {
            tp.columnMappings.clear();
            tp.columnMappings.reserve(tp.targetDefinition.columns.size());
            for (const auto &c : tp.targetDefinition.columns) {
                ColumnTypeMapping cm;
                cm.columnName = c.originalName.trimmed().isEmpty() ? c.name : c.originalName.trimmed();
                cm.targetColumnName = c.name;
                cm.sourceType = c.type;
                cm.targetType = c.type;
                cm.nullable = c.nullable;
                cm.primaryKey = c.primaryKey;
                tp.columnMappings.push_back(std::move(cm));
            }
        }

        QHash<QString, QString> colMap;
        QHash<QString, QString> exactColMap;
        auto &previousColumns = previousColumnMaps[&obj];
        QVector<QPair<int, QString>> pkPairs;
        for (int i = 0; i < tp.targetDefinition.columns.size(); ++i) {
            auto &col = tp.targetDefinition.columns[i];
            QString srcColName = col.originalName.trimmed().isEmpty() ? col.name : col.originalName.trimmed();
            if (i < tp.columnMappings.size()) {
                auto &cm = tp.columnMappings[i];
                if (cm.columnName.trimmed().isEmpty())
                    cm.columnName = srcColName;
                else
                    srcColName = cm.columnName.trimmed();
            }

            QString baseCol = srcColName;
            if (i < tp.columnMappings.size() && !tp.columnMappings[i].targetColumnName.trimmed().isEmpty() &&
                tp.columnMappings[i].targetColumnName.compare(srcColName, Qt::CaseInsensitive) != 0) {
                baseCol = tp.columnMappings[i].targetColumnName.trimmed();
            } else if (col.name.compare(srcColName, Qt::CaseInsensitive) != 0) {
                baseCol = col.name;
            }

            const QString nextColName = transformIdentifierCase(baseCol, casePolicy, target.driver);
            colMap.insert(keyFor(srcColName), nextColName);
            colMap.insert(keyFor(col.name), nextColName);
            exactColMap.insert(srcColName, nextColName);
            exactColMap.insert(col.name, nextColName);
            globalColumnTargetNameMap.insert(srcColName.toCaseFolded(), nextColName);
            globalColumnTargetNameMap.insert(col.name.toCaseFolded(), nextColName);
            previousColumns.insert(keyFor(col.name), nextColName);
            col.name = nextColName;
            if (i < tp.columnMappings.size())
                tp.columnMappings[i].targetColumnName = nextColName;
            if (col.primaryKey > 0)
                pkPairs.append({col.primaryKey, nextColName});
        }
        std::stable_sort(pkPairs.begin(), pkPairs.end(),
                         [](const auto &a, const auto &b) { return a.first < b.first; });
        obj.primaryKeyColumns.clear();
        for (const auto &p : pkPairs)
            obj.primaryKeyColumns.append(p.second);
        obj.hasPrimaryKey = !obj.primaryKeyColumns.isEmpty();

        tableNameMap.insert(keyFor(obj.name), obj.targetName);
        tableNameMap.insert(keyFor(obj.targetName), obj.targetName);
        exactTableNameMap.insert(obj.name, obj.targetName);
        exactTableNameMap.insert(obj.targetName, obj.targetName);
        ownExactColMaps.insert(&obj, exactColMap);
        ownFoldedColMaps.insert(&obj, colMap);
        exactTableColMaps.insert(obj.name, exactColMap);
        exactTableColMaps.insert(obj.targetName, std::move(exactColMap));
        tableColMaps.insert(keyFor(obj.name), colMap);
        tableColMaps.insert(keyFor(obj.targetName), std::move(colMap));
    }

    // Pass 2: Update table objects (indexes/constraints/FKs), regenerate DDLs/splitDdl/previews, and rewrite non-table DDLs.
    const auto procCtx = migration_proc::buildProceduralConversionContext(plan, source.driver);
    for (auto &obj : plan.objects) {
        QStringList objQuals = srcQuals;
        if (!obj.schema.trimmed().isEmpty() && !objQuals.contains(obj.schema.trimmed()))
            objQuals.append(obj.schema.trimmed());

        if (obj.kind == MigrationObjectKind::Table) {
            auto &tp = obj.tablePlan;
            const QHash<QString, QString> ownExactColMap = ownExactColMaps.value(&obj);
            const QHash<QString, QString> ownColMap = ownFoldedColMaps.value(&obj);

            for (int colIdx = 0; colIdx < tp.targetDefinition.columns.size(); ++colIdx) {
                auto &col = tp.targetDefinition.columns[colIdx];
                if (col.autoIncrement && !col.defaultExpression.trimmed().isEmpty()) {
                    DefaultExprIR autoIr = parseDefaultExprToIr(col.defaultExpression, source.driver);
                    if (autoIr.kind != DefaultExprKind::SequenceNextVal)
                        autoIr = parseDefaultExprToIr(col.defaultExpression, target.driver);
                    if (autoIr.kind == DefaultExprKind::SequenceNextVal)
                        col.defaultExpression.clear();
                }
                if (col.defaultExpression.trimmed().isEmpty()) continue;
                DefaultExprIR defIr = parseDefaultExprToIr(col.defaultExpression, target.driver);
                if (defIr.kind == DefaultExprKind::RawExpression && source.driver != target.driver && !obj.manuallyEdited)
                    defIr = parseDefaultExprToIr(col.defaultExpression, source.driver);
                if (defIr.kind == DefaultExprKind::SequenceNextVal) {
                    if (!effTargetSchema.trimmed().isEmpty())
                        defIr.sequenceSchema = effTargetSchema.trimmed();
                    defIr.sequenceName = transformIdentifierCase(defIr.sequenceName, casePolicy, target.driver);
                    if (plan.emulateSequencesWithTable && !migration_caps::capabilitiesFor(target.driver).supportsNativeSequences) {
                        col.defaultExpression.clear();
                        addUniqueNote(obj.conversionNotes, migration_seq::formatTableSequenceDefaultGuidance(target.driver, effTargetSchema, obj.targetName, col.name, defIr.sequenceName, !col.nullable));
                        if (!obj.manuallyEdited) escalateStatus(obj.conversionStatus, DdlConversionStatus::Warning);
                    } else {
                        QStringList defWarnings;
                        col.defaultExpression = renderDefaultExprFromIr(defIr, target.driver, obj.name + QLatin1Char('.') + col.name, &defWarnings);
                        for (const QString &dw : defWarnings) {
                            addUniqueNote(obj.conversionNotes, dw);
                            if (!obj.manuallyEdited) escalateStatus(obj.conversionStatus, DdlConversionStatus::Warning);
                        }
                    }
                } else if (!obj.manuallyEdited && source.driver != target.driver &&
                           defIr.kind != DefaultExprKind::RawExpression) {
                    QStringList defWarnings;
                    migration_caps::reconcileColumnTypeAndDefaultForTarget(
                        col, source.driver, target.driver, obj.name + QLatin1Char('.') + col.name, defWarnings);
                    if (colIdx < tp.columnMappings.size() && tp.columnMappings[colIdx].targetType != col.type)
                        tp.columnMappings[colIdx].targetType = col.type;
                    for (const QString &dw : defWarnings) {
                        addUniqueNote(obj.conversionNotes, dw);
                        escalateStatus(obj.conversionStatus, DdlConversionStatus::Warning);
                    }
                } else {
                    col.defaultExpression = rewriteSchemaAndDatabaseReferences(
                        col.defaultExpression, objQuals, effTargetSchema,
                        source.driver, target.driver, caseSensitiveMatching);
                }
            }

            for (auto &tobj : tp.targetDefinition.objects) {
                if (!tobj.name.trimmed().isEmpty()) {
                    QString baseObjName = tobj.name.trimmed();
                    if (!tobj.originalName.trimmed().isEmpty() &&
                        tobj.originalName.trimmed().compare(baseObjName, Qt::CaseInsensitive) == 0) {
                        baseObjName = tobj.originalName.trimmed();
                    }
                    tobj.name = transformIdentifierCase(baseObjName, casePolicy, target.driver);
                }

                auto mappedColumn = [&](const QString &c) {
                    if (ownExactColMap.contains(c))
                        return ownExactColMap.value(c);
                    const QString ck = keyFor(c);
                    return ownColMap.contains(ck) ? ownColMap.value(ck)
                                                  : transformIdentifierCase(c, casePolicy, target.driver);
                };
                for (QString &c : tobj.columns) {
                    c = mappedColumn(c);
                }

                if (tobj.kind == TableObjectKind::Index) {
                    if (classifyIndexStorageType(tobj.method) != IndexStorageType::ColumnStore) {
                        for (auto &included : tobj.referenceColumns)
                            included = mappedColumn(included);
                    }
                    auto keys = parseIndexKeysToIr(tobj, target.driver);
                    if (!keys && source.driver != target.driver)
                        keys = parseIndexKeysToIr(tobj, source.driver);
                    if (keys) {
                        const auto &previous = previousColumnMaps[&obj];
                        for (auto &key : *keys) {
                            // The current definition may already use previously mapped target names.
                            const auto name = previous.constFind(keyFor(key.column));
                            key.column = name == previous.constEnd() ? mappedColumn(key.column) : *name;
                        }
                        tobj.columns.clear();
                        for (const auto &key : *keys)
                            tobj.columns.append(key.column);
                        tobj.expression = renderIndexKeysFromIr(*keys, target.driver);
                    }
                    if (!tobj.constraint && source.driver != target.driver) {
                        const IndexMigrationDecision decision =
                            evaluateIndexMigration(tobj, source.driver, target.driver, tp.targetDefinition.columns);
                        tobj.migrationIssue =
                            decision.disposition == ConversionDisposition::Equivalent ? QString{} : decision.reason;
                        if (tobj.migrationIssue.isEmpty() && decision.ir.storageKind == IndexStorageType::BTree &&
                            !decision.ir.clustered)
                            tobj.method.clear();
                    }
                    if (!tobj.constraint) migration_qrw::disambiguateIndexName(tobj, obj.targetName, effTargetSchema, target.driver, seenIdxNamesBySchema, obj.conversionNotes);
                }

                if (tobj.kind == TableObjectKind::ForeignKey) {
                    const QString rawRefTable = tobj.referenceTable.trimmed();
                    if (!rawRefTable.isEmpty()) {
                        const QString refKey = keyFor(rawRefTable);
                        const bool hasExactRef = exactTableNameMap.contains(rawRefTable);
                        const QString nextRefTable = hasExactRef ? exactTableNameMap.value(rawRefTable) : (tableNameMap.contains(refKey) ? tableNameMap.value(refKey) : transformIdentifierCase(rawRefTable, casePolicy, target.driver));
                        const QHash<QString, QString> refExactColMap = exactTableColMaps.value(rawRefTable);
                        const QHash<QString, QString> refColMap = tableColMaps.value(refKey);
                        for (QString &rc : tobj.referenceColumns) {
                            if (hasExactRef && refExactColMap.contains(rc)) rc = refExactColMap.value(rc);
                            else { const QString rck = keyFor(rc); rc = refColMap.contains(rck) ? refColMap.value(rck) : transformIdentifierCase(rc, casePolicy, target.driver); }
                        }
                        tobj.referenceTable = nextRefTable;
                    }
                    normalizeForeignKeyReferenceTarget(tobj, target.driver, effTargetSchema, scopedDst.database, objQuals, cs);
                    migration_qrw::disambiguateForeignKeyName(tobj, effTargetSchema, target.driver, seenFkNamesBySchema, obj.conversionNotes, obj.conversionStatus, obj.manuallyEdited);
                }
            }

            if (!tp.targetDefinition.columns.isEmpty()) {
                try {
                    TableDefinition createDef = tp.targetDefinition;
                    if (createDef.primaryKeySystemGenerated ||
                        isSystemGeneratedConstraintName(target.driver, createDef.primaryKeyName))
                        createDef.primaryKeyName.clear();
                    tp.createTableDdl = createTableSql(scopedDst, createDef);
                } catch (const std::exception &) {
                }

                obj.splitDdl = buildSplitTableDdl(scopedDst, tp.targetDefinition);
                rewriteSplitDdlQualifiers(obj.splitDdl, objQuals, effTargetSchema,
                                          source.driver, target.driver, caseSensitiveMatching);
                populateTableSubObjects(source, target, obj, objQuals, plan.targetSchema, caseSensitiveMatching, nullptr);

                if (!obj.manuallyEdited) {
                    const QString stage2Ddl = composeStage2TableDdl(obj.splitDdl);
                    if (!stage2Ddl.isEmpty()) {
                        obj.convertedDdl = stage2Ddl;
                    } else if (!tp.createTableDdl.trimmed().isEmpty()) {
                        obj.convertedDdl = rewriteSchemaAndDatabaseReferences(
                            tp.createTableDdl.trimmed(), objQuals, effTargetSchema,
                            source.driver, target.driver, caseSensitiveMatching);
                    } else {
                        obj.convertedDdl = rewriteSchemaAndDatabaseReferences(
                            obj.convertedDdl, objQuals, effTargetSchema,
                            source.driver, target.driver, caseSensitiveMatching);
                        obj.convertedDdl = rewriteObjectNameInDdl(
                            obj.convertedDdl, obj.kind, obj.name, obj.targetName, target.driver);
                    }
                }
            } else {
                rewriteSplitDdlQualifiers(obj.splitDdl, objQuals, effTargetSchema,
                                          source.driver, target.driver, caseSensitiveMatching);
                if (!obj.manuallyEdited) {
                    obj.convertedDdl = rewriteSchemaAndDatabaseReferences(
                        obj.convertedDdl, objQuals, effTargetSchema,
                        source.driver, target.driver, caseSensitiveMatching);
                    obj.convertedDdl = rewriteObjectNameInDdl(
                        obj.convertedDdl, obj.kind, obj.name, obj.targetName, target.driver);
                }
            }

            const auto preview = buildTableDataSqlPreview(source, scopedDst, obj, plan.dataConflict);
            obj.previewSelectSql = preview.first;
            obj.previewInsertSql = preview.second;
        } else if (!obj.manuallyEdited) {
            rewriteNonTableObjectWithPolicy(source, target, effTargetSchema, objQuals, casePolicy,
                                            caseSensitiveMatching, objectTargetNameMap,
                                            globalColumnTargetNameMap, knownObjects, &procCtx, obj);
        }
    }
}


namespace {

struct ParsedMaterializedViewSpec {
    bool parsed = false;
    QString schema;
    QString name;
    QString columnList;
    QString optionsClause;
    QString query;
    QStringList incrementalClauses;
    bool withNoData = false;
};

QString stripLeadingCommentsAndBatches(const QString &ddl) {
    QString work = ddl.trimmed();
    work.remove(QRegularExpression(QStringLiteral("(?mi)^\\s*SET\\s+(?:ANSI_NULLS|QUOTED_IDENTIFIER|NOCOUNT)\\s+(?:ON|OFF)\\s*;?\\s*$")));
    work.remove(QRegularExpression(QStringLiteral("(?mi)^\\s*GO\\s*;?\\s*$")));
    int pos = 0;
    const int n = work.size();
    while (pos < n) {
        while (pos < n && work[pos].isSpace())
            ++pos;
        if (pos + 1 < n && work[pos] == QLatin1Char('-') && work[pos + 1] == QLatin1Char('-')) {
            const int nl = work.indexOf(QLatin1Char('\n'), pos + 2);
            if (nl < 0)
                return {};
            pos = nl + 1;
            continue;
        }
        if (pos + 1 < n && work[pos] == QLatin1Char('/') && work[pos + 1] == QLatin1Char('*')) {
            const int endBlk = work.indexOf(QStringLiteral("*/"), pos + 2);
            if (endBlk < 0)
                return {};
            pos = endBlk + 2;
            continue;
        }
        break;
    }
    return work.mid(pos).trimmed();
}

ParsedMaterializedViewSpec parseMaterializedViewDdl(const QString &ddl) {
    ParsedMaterializedViewSpec spec;
    const QString clean = stripLeadingCommentsAndBatches(ddl);
    static const QRegularExpression headRx(
        QStringLiteral(R"sql(^\s*CREATE\s+(?:OR\s+REPLACE\s+)?MATERIALIZED\s+VIEW\s+(?:IF\s+NOT\s+EXISTS\s+)?((?:(?:"(?:[^"]|"")*"|`(?:[^`]|``)*`|\[(?:[^\]]|\]\])*\]|[A-Za-z_][\w$#]*)\s*\.\s*)?(?:"(?:[^"]|"")*"|`(?:[^`]|``)*`|\[(?:[^\]]|\]\])*\]|[A-Za-z_][\w$#]*))\s*([\s\S]+)$)sql"),
        QRegularExpression::CaseInsensitiveOption);
    const auto hm = headRx.match(clean);
    if (!hm.hasMatch())
        return spec;

    const QString rawQual = hm.captured(1).trimmed();
    int p = 0;
    SqlIdentToken t1;
    if (parseSqlIdentAt(rawQual, 0, p, t1)) {
        while (p < rawQual.size() && rawQual[p].isSpace())
            ++p;
        if (p < rawQual.size() && rawQual[p] == QLatin1Char('.')) {
            ++p;
            while (p < rawQual.size() && rawQual[p].isSpace())
                ++p;
            SqlIdentToken t2;
            int p2 = p;
            if (parseSqlIdentAt(rawQual, p, p2, t2)) {
                spec.schema = t1.unquoted;
                spec.name = t2.unquoted;
            }
        } else {
            spec.name = t1.unquoted;
        }
    }
    if (spec.name.isEmpty())
        return spec;

    QString rest = hm.captured(2).trimmed();
    if (rest.startsWith(QLatin1Char('('))) {
        int depth = 0;
        bool inStr = false;
        int closeIdx = -1;
        for (int i = 0; i < rest.size(); ++i) {
            const QChar ch = rest[i];
            if (inStr) {
                if (ch == QLatin1Char('\'')) {
                    if (i + 1 < rest.size() && rest[i + 1] == QLatin1Char('\''))
                        ++i;
                    else
                        inStr = false;
                }
                continue;
            }
            if (ch == QLatin1Char('\'')) {
                inStr = true;
            } else if (ch == QLatin1Char('(')) {
                ++depth;
            } else if (ch == QLatin1Char(')')) {
                --depth;
                if (depth == 0) {
                    closeIdx = i;
                    break;
                }
            }
        }
        if (closeIdx > 0) {
            spec.columnList = rest.left(closeIdx + 1).trimmed();
            rest = rest.mid(closeIdx + 1).trimmed();
        }
    }

    // Locate top-level AS <SELECT|WITH>
    int asKeywordPos = -1;
    int depth = 0;
    bool inStr = false;
    for (int i = 0; i < rest.size(); ++i) {
        const QChar ch = rest[i];
        if (inStr) {
            if (ch == QLatin1Char('\'')) {
                if (i + 1 < rest.size() && rest[i + 1] == QLatin1Char('\''))
                    ++i;
                else
                    inStr = false;
            }
            continue;
        }
        if (ch == QLatin1Char('\'')) {
            inStr = true;
            continue;
        }
        if (ch == QLatin1Char('(')) {
            ++depth;
            continue;
        }
        if (ch == QLatin1Char(')') && depth > 0) {
            --depth;
            continue;
        }
        if (depth == 0 && (i == 0 || !isSqlIdentChar(rest[i - 1])) &&
            i + 2 <= rest.size() && rest.mid(i, 2).compare(QStringLiteral("AS"), Qt::CaseInsensitive) == 0 &&
            (i + 2 == rest.size() || rest[i + 2].isSpace() || rest[i + 2] == QLatin1Char('('))) {
            asKeywordPos = i;
            break;
        }
    }
    if (asKeywordPos < 0)
        return spec;

    spec.optionsClause = rest.left(asKeywordPos).trimmed();
    QString query = rest.mid(asKeywordPos + 2).trimmed();
    if (query.endsWith(QLatin1Char(';')))
        query.chop(1);
    query = query.trimmed();

    static const QRegularExpression withNoDataTailRx(
        QStringLiteral("\\s+WITH\\s+(NO\\s+)?DATA\\s*$"), QRegularExpression::CaseInsensitiveOption);
    if (const auto wm = withNoDataTailRx.match(query); wm.hasMatch()) {
        spec.withNoData = !wm.captured(1).trimmed().isEmpty();
        query = query.left(wm.capturedStart()).trimmed();
    }

    const QString optUpper = spec.optionsClause.toUpper();
    if (optUpper.contains(QStringLiteral("BUILD DEFERRED")))
        spec.withNoData = true;
    if (QRegularExpression(QStringLiteral("\\bREFRESH\\s+FAST\\b"), QRegularExpression::CaseInsensitiveOption).match(spec.optionsClause).hasMatch())
        spec.incrementalClauses << QStringLiteral("REFRESH FAST");
    else if (QRegularExpression(QStringLiteral("\\bREFRESH\\s+FORCE\\b"), QRegularExpression::CaseInsensitiveOption).match(spec.optionsClause).hasMatch())
        spec.incrementalClauses << QStringLiteral("REFRESH FORCE");
    else if (QRegularExpression(QStringLiteral("\\bINCREMENTAL\\b"), QRegularExpression::CaseInsensitiveOption).match(spec.optionsClause).hasMatch())
        spec.incrementalClauses << QStringLiteral("INCREMENTAL");
    if (QRegularExpression(QStringLiteral("\\bON\\s+COMMIT\\b"), QRegularExpression::CaseInsensitiveOption).match(spec.optionsClause).hasMatch())
        spec.incrementalClauses << QStringLiteral("ON COMMIT");
    if (QRegularExpression(QStringLiteral("\\bENABLE\\s+QUERY\\s+REWRITE\\b"), QRegularExpression::CaseInsensitiveOption).match(spec.optionsClause).hasMatch())
        spec.incrementalClauses << QStringLiteral("ENABLE QUERY REWRITE");

    spec.parsed = !query.isEmpty();
    spec.query = query;
    return spec;
}

bool stripPartitionAndStorageTail(const QString &tableDdl, QString &baseTableDdlOut, QString &detectedPartitionClauseOut) {
    baseTableDdlOut.clear();
    detectedPartitionClauseOut.clear();
    const QString clean = stripLeadingCommentsAndBatches(tableDdl);
    static const QRegularExpression createTblRx(
        QStringLiteral("^\\s*CREATE\\s+(?:GLOBAL\\s+TEMPORARY\\s+|LOCAL\\s+TEMPORARY\\s+|TEMPORARY\\s+)?TABLE\\b"),
        QRegularExpression::CaseInsensitiveOption);
    if (!createTblRx.match(clean).hasMatch())
        return false;

    const int openParen = clean.indexOf(QLatin1Char('('));
    if (openParen < 0)
        return false;

    int depth = 0;
    bool inStr = false;
    int closeParen = -1;
    const int n = clean.size();
    for (int i = openParen; i < n; ++i) {
        const QChar ch = clean[i];
        if (inStr) {
            if (ch == QLatin1Char('\'')) {
                if (i + 1 < n && clean[i + 1] == QLatin1Char('\''))
                    ++i;
                else
                    inStr = false;
            }
            continue;
        }
        if (ch == QLatin1Char('\'')) {
            inStr = true;
        } else if (ch == QLatin1Char('(')) {
            ++depth;
        } else if (ch == QLatin1Char(')')) {
            --depth;
            if (depth == 0) {
                closeParen = i;
                break;
            }
        }
    }
    if (closeParen < 0)
        return false;

    QString tail = clean.mid(closeParen + 1).trimmed();
    if (tail.endsWith(QLatin1Char(';')))
        tail.chop(1);
    tail = tail.trimmed();
    if (tail.isEmpty())
        return false;

    static const QRegularExpression partTailRx(
        QStringLiteral("\\b((?:SUB)?PARTITION\\s+BY\\b[^;]*|\\bON\\s+(?:\\[[A-Za-z_][\\w]*\\]|\"[A-Za-z_][\\w]*\"|[A-Za-z_][\\w]*)\\s*\\([^)]+\\))"),
        QRegularExpression::CaseInsensitiveOption);
    if (const auto pm = partTailRx.match(tail); pm.hasMatch()) {
        detectedPartitionClauseOut = pm.captured(1).simplified().left(96);
        baseTableDdlOut = clean.left(closeParen + 1) + QLatin1Char(';');
        return true;
    }
    return false;
}

QStringList splitTopLevelCommaItems(const QString &body) {
    QStringList items;
    QString cur;
    int depth = 0;
    bool inStr = false;
    bool inIdent = false;
    QChar identClose;
    for (int i = 0; i < body.size(); ++i) {
        const QChar ch = body[i];
        if (inStr) {
            cur.append(ch);
            if (ch == QLatin1Char('\'')) {
                if (i + 1 < body.size() && body[i + 1] == QLatin1Char('\''))
                    cur.append(body[++i]);
                else
                    inStr = false;
            }
            continue;
        }
        if (inIdent) {
            cur.append(ch);
            if (ch == identClose)
                inIdent = false;
            continue;
        }
        if (ch == QLatin1Char('\'')) {
            inStr = true;
            cur.append(ch);
            continue;
        }
        if (ch == QLatin1Char('"') || ch == QLatin1Char('`')) {
            inIdent = true;
            identClose = ch;
            cur.append(ch);
            continue;
        }
        if (ch == QLatin1Char('[')) {
            inIdent = true;
            identClose = QLatin1Char(']');
            cur.append(ch);
            continue;
        }
        if (ch == QLatin1Char('(')) {
            ++depth;
            cur.append(ch);
            continue;
        }
        if (ch == QLatin1Char(')') && depth > 0) {
            --depth;
            cur.append(ch);
            continue;
        }
        if (ch == QLatin1Char(',') && depth == 0) {
            const QString t = cur.trimmed();
            if (!t.isEmpty())
                items.append(t);
            cur.clear();
            continue;
        }
        cur.append(ch);
    }
    const QString t = cur.trimmed();
    if (!t.isEmpty())
        items.append(t);
    return items;
}

QString buildPartitionDegradedTableDdl(const QString &baseTableDdl,
                                       DatabaseKind sourceKind,
                                       DatabaseKind targetKind,
                                       QStringList &notes) {
    static const QRegularExpression hdrRx(
        QStringLiteral(R"sql(^\s*CREATE\s+(?:(?:GLOBAL|LOCAL)\s+)?(?:TEMPORARY\s+)?TABLE\s+(?:IF\s+NOT\s+EXISTS\s+)?((?:(?:"(?:[^"]|"")*"|`(?:[^`]|``)*`|\[(?:[^\]]|\]\])*\]|[A-Za-z_][\w$#]*)\s*\.\s*)?(?:"(?:[^"]|"")*"|`(?:[^`]|``)*`|\[(?:[^\]]|\]\])*\]|[A-Za-z_][\w$#]*))\s*\(([\s\S]*)\)\s*;?\s*$)sql"),
        QRegularExpression::CaseInsensitiveOption);
    const auto hm = hdrRx.match(baseTableDdl.trimmed());
    if (!hm.hasMatch())
        return {};

    QString tblSchema;
    QString tblName;
    {
        const QString rawQual = hm.captured(1).trimmed();
        int p = 0;
        SqlIdentToken t1;
        if (parseSqlIdentAt(rawQual, 0, p, t1)) {
            while (p < rawQual.size() && rawQual[p].isSpace())
                ++p;
            if (p < rawQual.size() && rawQual[p] == QLatin1Char('.')) {
                ++p;
                while (p < rawQual.size() && rawQual[p].isSpace())
                    ++p;
                SqlIdentToken t2;
                int p2 = p;
                if (parseSqlIdentAt(rawQual, p, p2, t2)) {
                    tblSchema = t1.unquoted;
                    tblName = t2.unquoted;
                }
            } else {
                tblName = t1.unquoted;
            }
        }
    }
    if (tblName.isEmpty())
        return {};

    TableDefinition def;
    def.node.kind = QStringLiteral("table");
    def.node.object = def.node.name = tblName;
    if (isMySqlFamily(targetKind))
        def.node.database = tblSchema;
    else if (targetKind == K::SQLite)
        def.node.schema = tblSchema.isEmpty() ? QStringLiteral("main") : tblSchema;
    else
        def.node.schema = tblSchema;

    QStringList pkCols;
    const QStringList items = splitTopLevelCommaItems(hm.captured(2));
    for (const QString &rawItem : items) {
        const QString item = rawItem.trimmed();
        if (item.isEmpty())
            continue;
        static const QRegularExpression tblConstraintRx(
            QStringLiteral("^(?:CONSTRAINT\\s+(?:[`\"\\[]?[^`\"\\[\\]\\s]+[`\"\\]]?)\\s+)?(PRIMARY\\s+KEY|UNIQUE|FOREIGN\\s+KEY|CHECK|INDEX|KEY)\\b"),
            QRegularExpression::CaseInsensitiveOption);
        if (const auto cm = tblConstraintRx.match(item); cm.hasMatch()) {
            if (cm.captured(1).simplified().toUpper() == QLatin1String("PRIMARY KEY")) {
                const int lp = item.indexOf(QLatin1Char('('));
                const int rp = item.lastIndexOf(QLatin1Char(')'));
                if (lp > 0 && rp > lp) {
                    for (const QString &pk : splitTopLevelCommaItems(item.mid(lp + 1, rp - lp - 1))) {
                        int endPos = 0;
                        SqlIdentToken tok;
                        if (parseSqlIdentAt(pk.trimmed(), 0, endPos, tok) && !tok.unquoted.isEmpty())
                            pkCols.append(tok.unquoted);
                    }
                }
            }
            continue;
        }

        int pos = 0;
        SqlIdentToken colTok;
        if (!parseSqlIdentAt(item, 0, pos, colTok) || colTok.unquoted.isEmpty())
            continue;
        QString rest = item.mid(pos).trimmed();
        static const QRegularExpression typeRx(
            QStringLiteral("^([A-Za-z_][A-Za-z0-9_]*(?:\\s+PRECISION|\\s+VARYING|\\s+WITH\\s+(?:LOCAL\\s+)?TIME\\s+ZONE|\\s+WITHOUT\\s+TIME\\s+ZONE)?(?:\\s*\\([^)]*\\))?(?:\\s+(?:UNSIGNED|SIGNED))?)([\\s\\S]*)$"),
            QRegularExpression::CaseInsensitiveOption);
        const auto tm = typeRx.match(rest);
        if (!tm.hasMatch())
            continue;
        const QString srcType = tm.captured(1).simplified();
        const QString attrs = tm.captured(2).trimmed();

        TableColumn col;
        col.name = col.originalName = colTok.unquoted;
        col.type = mapColumnTypeBetweenDialects(srcType, sourceKind, targetKind);
        col.nullable = !QRegularExpression(QStringLiteral("\\bNOT\\s+NULL\\b"), QRegularExpression::CaseInsensitiveOption).match(attrs).hasMatch();
        col.autoIncrement = QRegularExpression(QStringLiteral("\\b(?:AUTO_INCREMENT|IDENTITY)\\b"), QRegularExpression::CaseInsensitiveOption).match(attrs).hasMatch();
        if (QRegularExpression(QStringLiteral("\\bPRIMARY\\s+KEY\\b"), QRegularExpression::CaseInsensitiveOption).match(attrs).hasMatch()) {
            col.primaryKey = 1;
            col.nullable = false;
        }
        if (const auto dm = QRegularExpression(QStringLiteral("\\bDEFAULT\\s+([^\\s]+(?:\\s*\\([^)]*\\))?)"),
                                               QRegularExpression::CaseInsensitiveOption).match(attrs);
            dm.hasMatch() && !col.autoIncrement) {
            QStringList defWarn;
            col.defaultExpression = dm.captured(1).trimmed();
            migration_caps::reconcileColumnTypeAndDefaultForTarget(col, sourceKind, targetKind, col.name, defWarn);
            for (const QString &w : defWarn)
                addUniqueNote(notes, w);
        }
        def.columns.push_back(std::move(col));
    }

    if (!pkCols.isEmpty()) {
        for (int i = 0; i < pkCols.size(); ++i) {
            for (auto &c : def.columns) {
                if (c.name.compare(pkCols[i], Qt::CaseInsensitive) == 0) {
                    c.primaryKey = i + 1;
                    c.nullable = false;
                }
            }
        }
    }

    if (def.columns.isEmpty())
        return {};

    ConnectionProfile targetProf;
    targetProf.driver = targetKind;
    targetProf.database = isMySqlFamily(targetKind) ? tblSchema : QString();
    try {
        const QString ddl = createTableSql(targetProf, def).trimmed();
        return hasExecutableSqlTokens(ddl, targetKind) ? ddl : QString{};
    } catch (const std::exception &) {
        return {};
    }
}

} // namespace

QString convertObjectDdl(const QString &sourceDdl, MigrationObjectKind kind,
                         DatabaseKind sourceKind, DatabaseKind targetKind,
                         QStringList &notes, DdlConversionStatus &status) {
    return convertObjectDdlWithContext(sourceDdl, kind, sourceKind, targetKind, nullptr, notes, status);
}

QString convertObjectDdlWithContext(const QString &sourceDdl, MigrationObjectKind kind,
                                    DatabaseKind sourceKind, DatabaseKind targetKind,
                                    const migration_proc::ProceduralConversionContext *procCtx,
                                    QStringList &notes, DdlConversionStatus &status) {
    notes.clear();
    status = DdlConversionStatus::AutoSuccess;

    const QString trimmed = sourceDdl.trimmed();
    if (trimmed.isEmpty()) {
        notes << QStringLiteral("源对象 DDL 为空，无法自动转换");
        status = DdlConversionStatus::ManualRequired;
        return {};
    }

    if (sourceKind == targetKind && sourceKind != K::Unknown)
        return trimmed;

    const QString cleanSource = stripLeadingCommentsAndBatches(trimmed);

    // 0. Standalone SQL Server / engine partition function or partition scheme DDL -> Skippable (never comment-only DDL).
    static const QRegularExpression standalonePartRx(
        QStringLiteral("^\\s*(?:CREATE|ALTER)\\s+PARTITION\\s+(?:FUNCTION|SCHEME)\\b"),
        QRegularExpression::CaseInsensitiveOption);
    if (standalonePartRx.match(cleanSource).hasMatch()) {
        addUniqueNote(notes, QStringLiteral("源库分区函数/分区方案对象属于物理存储分布定义，目标库无独立等价对象，已标记跳过（不影响逻辑表结构与数据完整性）"));
        status = DdlConversionStatus::Skippable;
        return {};
    }

    // 0b. Columnstore index DDL routed via convertObjectDdl -> Skippable (never comment-only DDL).
    if (kind == MigrationObjectKind::Index) {
        static const QRegularExpression colStoreRx(
            QStringLiteral("^\\s*CREATE\\s+(?:(UNIQUE)\\s+)?(?:CLUSTERED\\s+|NONCLUSTERED\\s+)?(?:COLUMNSTORE|COLUMNAR)\\s+INDEX\\b"),
            QRegularExpression::CaseInsensitiveOption);
        if (const auto cm = colStoreRx.match(cleanSource); cm.hasMatch()) {
            const bool isUnique = !cm.captured(1).trimmed().isEmpty();
            if (isUnique) {
                addUniqueNote(notes, QStringLiteral("唯一列存储索引承载唯一性约束，需在目标库人工核验唯一键替代方案"));
                status = DdlConversionStatus::ManualRequired;
                return {};
            }
            if (targetKind != K::SQLServer) {
                addUniqueNote(notes, QStringLiteral("目标数据库缺少等价的列存储索引能力，已标记跳过（不影响表结构、主键及数据完整性）"));
                status = DdlConversionStatus::Skippable;
                return {};
            }
        }
    }

    // 1. Structured metadata objects route through canonical M + N IR directly.
    if (kind == MigrationObjectKind::Sequence) {
        const SequenceSpecIR seqIr = parseSequenceDdlToIr(trimmed, sourceKind);
        if (seqIr.parsed) {
            const QString rendered = (!migration_caps::capabilitiesFor(targetKind).supportsNativeSequences && procCtx && procCtx->emulateSequencesWithTable)
                                         ? migration_seq::renderEmulatedSequenceDdl(seqIr, targetKind, procCtx, notes, status)
                                         : renderSequenceIr(seqIr, targetKind, notes, status);
            if (!rendered.trimmed().isEmpty() && hasExecutableSqlTokens(rendered, targetKind))
                return rendered;
            if (status == DdlConversionStatus::Skippable || status == DdlConversionStatus::ManualRequired)
                return {};
        }
    }
    if (kind == MigrationObjectKind::Type) {
        const CustomTypeSpecIR typeIr = parseCustomTypeDdlToIr(trimmed, sourceKind);
        if (typeIr.parsed) {
            const QString rendered = renderCustomTypeIr(typeIr, targetKind, notes, status);
            if (!rendered.trimmed().isEmpty() && hasExecutableSqlTokens(rendered, targetKind))
                return rendered;
            if (status == DdlConversionStatus::ManualRequired || status == DdlConversionStatus::Skippable)
                return {};
        }
    }

    if (kind == MigrationObjectKind::Package) {
        const auto tCaps = migration_caps::capabilitiesFor(targetKind);
        if (tCaps.supportsPackages && tCaps.usesPlSqlProceduralFamily && migration_caps::capabilitiesFor(sourceKind).usesPlSqlProceduralFamily) { escalateStatus(status, DdlConversionStatus::Warning); return trimmed; }
        if (!tCaps.supportsPackages) {
            const QString decomp = migration_pkg::decomposePackageForTarget(trimmed, sourceKind, targetKind, procCtx, notes, status);
            if (!decomp.trimmed().isEmpty() && hasExecutableSqlTokens(decomp, targetKind)) return decomp;
            if (status == DdlConversionStatus::Skippable || status == DdlConversionStatus::ManualRequired) return {};
        }
    }
    if (kind == MigrationObjectKind::Trigger) {
        QString compiledSql;
        if (sourceKind != K::SQLServer && migration_proc::tryConvertProceduralStrictViaCompiler(trimmed, kind, sourceKind, targetKind, procCtx, compiledSql, notes, status)) return compiledSql;
        const auto ir = parseTriggerHeaderToIr(trimmed, sourceKind);
        if (ir.parsed) {
            const QString rendered = migration_caps::capabilitiesFor(targetKind).usesSqlPsmProceduralFamily ? migration_caps::renderTriggerSqlPsmWithContext(ir, targetKind, procCtx, notes, status) : renderTriggerFromIr(ir, targetKind, notes, status);
            return hasExecutableSqlTokens(rendered, targetKind) ? rendered : QString{};
        }
        if (migration_caps::tryConvertProceduralViaCompiler(trimmed, kind, sourceKind, targetKind, compiledSql, notes, status)) return compiledSql;
    }
    if (kind == MigrationObjectKind::Procedure || kind == MigrationObjectKind::Function) {
        QString compiledSql;
        if (sourceKind != K::SQLServer && migration_proc::tryConvertProceduralStrictViaCompiler(trimmed, kind, sourceKind, targetKind, procCtx, compiledSql, notes, status)) return compiledSql;
        const auto ir = parseRoutineHeaderToIr(trimmed, sourceKind, kind == MigrationObjectKind::Function);
        if (ir.parsed) {
            const auto tCaps = migration_caps::capabilitiesFor(targetKind);
            const QString rendered = (tCaps.usesSqlPsmProceduralFamily || tCaps.usesPlPgSqlProceduralFamily) ? migration_caps::renderRoutineFromIrWithCapabilities(ir, targetKind, notes, status, {}, procCtx) : renderRoutineFromIr(ir, targetKind, notes, status);
            return hasExecutableSqlTokens(rendered, targetKind) ? rendered : QString{};
        }
        if (migration_caps::tryConvertProceduralViaCompiler(trimmed, kind, sourceKind, targetKind, compiledSql, notes, status)) return compiledSql;
    }

    // Convert query and table DDL through the SQL compiler IR.
    QString candidate = trimmed;
    QString compilerFailure;
    bool compilerSucceeded = false;
    const auto srcDialect = compilerDialectFor(sourceKind);
    const auto dstDialect = compilerDialectFor(targetKind);
    if (srcDialect && dstDialect && kind != MigrationObjectKind::Package && kind != MigrationObjectKind::DbLink) {
        auto tryCompiler = [&](const QString &input, sql::compiler::SqlExtension targetExtension,
                               bool viewQuery = false, bool enableCanonicalMatrix = false,
                               sql::compiler::ConversionMode mode = sql::compiler::ConversionMode::Strict) -> bool {
            try {
                sql::compiler::ConversionOptions opts;
                if (const auto sp = compilerProfileFor(sourceKind))
                    opts.language.extension = sp->extension;
                sql::compiler::LanguageOptions tl;
                tl.extension = targetExtension;
                opts.targetLanguage = tl;
                opts.allowDamengReadOnlyQuery = viewQuery;
                opts.allowDdlTransactionChange = (kind == MigrationObjectKind::Table);
                opts.enableCanonicalFunctionMatrix = enableCanonicalMatrix;
                opts.mode = mode; opts.maxModelBytes = 0;
                sql::compiler::ConversionResult conv;
                if (viewQuery && mode != sql::compiler::ConversionMode::BestEffortAnnotated) {
                    sql::optimizer::IrQueryConversionOptions irOpts; irOpts.conversion = opts; irOpts.fallbackToAstConverter = true;
                    conv = sql::optimizer::convertQueryViaIr({*srcDialect, opts.language.extension}, {*dstDialect, targetExtension}, input.toStdString(), irOpts).conversion;
                } else { conv = sql::compiler::convertSql(*srcDialect, *dstDialect, input.toStdString(), opts); }
                if (conv.ok() && !conv.sql.empty()) {
                    const QString nextSql = QString::fromStdString(conv.sql).trimmed();
                    if (!hasExecutableSqlTokens(nextSql, targetKind))
                        return false;
                    candidate = nextSql;
                    for (const auto &n : conv.notes) {
                        if (notes.size() < 20)
                            addUniqueNote(notes, QString::fromStdString(n));
                    }
                    if (!conv.notes.empty())
                        escalateStatus(status, DdlConversionStatus::Warning);
                    if (enableCanonicalMatrix || mode == sql::compiler::ConversionMode::Portable) {
                        const auto &fid = conv.fidelity;
                        if (fid.approximateCount > 0 || fid.manualReviewCount > 0 || fid.unsupportedCount > 0) {
                            escalateStatus(status, DdlConversionStatus::Warning);
                            addUniqueNote(notes, quesail::trText(
                                QStringLiteral("规范函数矩阵已转换部分语法，请复核保真度提示（近似 %1 · 需人工复核 %2）"))
                                .arg(fid.approximateCount)
                                .arg(fid.manualReviewCount));
                        }
                        for (const auto &entry : fid.entries) {
                            if (notes.size() >= 20)
                                break;
                            if (entry.level == sql::compiler::FidelityLevel::Approximate ||
                                entry.level == sql::compiler::FidelityLevel::ManualReviewRequired ||
                                entry.level == sql::compiler::FidelityLevel::Unsupported) {
                                addUniqueNote(notes, quesail::trText(QStringLiteral("%1 -> %2：%3"))
                                    .arg(QString::fromStdString(entry.sourceConstruct),
                                         QString::fromStdString(entry.targetConstruct),
                                         QString::fromStdString(entry.detail)));
                            }
                        }
                    }
                    if (!conv.changes.empty() && notes.isEmpty()) {
                        addUniqueNote(notes, quesail::trText(QStringLiteral("统一 SQL 编译器 IR 已完成 %1 处跨方言语法转换")).arg(conv.changes.size()));
                    }
                    return true;
                }
                if (!conv.diagnostics.empty()) {
                    const auto &diagnostic = conv.diagnostics.front();
                    compilerFailure = QString::fromStdString(diagnostic.message);
                }
            } catch (const std::exception &e) {
                compilerFailure = QString::fromUtf8(e.what());
            }
            return false;
        };

        const auto dstExt = compilerExtensionFor(targetKind);
        auto convertThroughCompilerIr = [&](const QString &input, bool viewQuery = false,
                                            bool enableCanonicalMatrix = false,
                                            sql::compiler::ConversionMode mode = sql::compiler::ConversionMode::Strict) {
            return tryCompiler(input, dstExt, viewQuery, enableCanonicalMatrix, mode) ||
                   (dstExt != sql::compiler::SqlExtension::None &&
                    !(viewQuery && dstExt == sql::compiler::SqlExtension::Dameng) &&
                    tryCompiler(input, sql::compiler::SqlExtension::None, viewQuery, enableCanonicalMatrix, mode));
        };

        if (kind == MigrationObjectKind::MaterializedView) {
            const ParsedMaterializedViewSpec mv = parseMaterializedViewDdl(trimmed);
            if (mv.parsed) {
                QString convertedQuery;
                bool queryOk = convertThroughCompilerIr(mv.query, true);
                if (queryOk)
                    convertedQuery = candidate;
                if (!queryOk) {
                    const QString normalizedQuery = lowerPortableQueryFunctionsForCompilerIr(
                        mv.query, sourceKind, targetKind, notes, status);
                    if (!normalizedQuery.isEmpty() && normalizedQuery != mv.query.trimmed()) {
                        queryOk = convertThroughCompilerIr(normalizedQuery, true);
                        if (queryOk)
                            convertedQuery = candidate;
                    }
                    if (!queryOk && !normalizedQuery.isEmpty()) {
                        convertedQuery = rewriteSchemaAndDatabaseReferences(
                            normalizedQuery, {}, {}, sourceKind, targetKind, false);
                        queryOk = hasExecutableSqlTokens(convertedQuery, targetKind);
                    }
                }
                if (queryOk) {
                    const QString qMv = mv.schema.isEmpty()
                                            ? quoteIdentifier(mv.name, targetKind)
                                            : (quoteIdentifier(mv.schema, targetKind) + QLatin1Char('.') + quoteIdentifier(mv.name, targetKind));
                    const QString colClause = mv.columnList.isEmpty() ? QString() : (QLatin1Char(' ') + mv.columnList);
                    const QString degradedList = mv.incrementalClauses.join(QStringLiteral(", "));

                    if (isPostgresFamily(targetKind)) {
                        if (!mv.incrementalClauses.isEmpty()) {
                            addUniqueNote(notes, quesail::trText(QStringLiteral("物化视图刷新特性（%1）在目标库不支持增量或提交时刷新，已降级为全量刷新（REFRESH MATERIALIZED VIEW）"))
                                                     .arg(degradedList));
                        } else {
                            addUniqueNote(notes, QStringLiteral("已通过物化视图 IR 转换为目标方言物化视图，请按调度策略执行全量刷新"));
                        }
                        escalateStatus(status, DdlConversionStatus::Warning);
                        const QString dataClause = mv.withNoData ? QStringLiteral("\nWITH NO DATA") : QStringLiteral("\nWITH DATA");
                        return QStringLiteral("CREATE MATERIALIZED VIEW %1%2 AS\n%3%4;")
                            .arg(qMv, colClause, convertedQuery.trimmed(), dataClause);
                    }
                    if (usesOracleSql(targetKind) || targetKind == K::Dameng || targetKind == K::YashanDb) {
                        if (!mv.incrementalClauses.isEmpty()) {
                            addUniqueNote(notes, quesail::trText(QStringLiteral("源库物化视图刷新策略（%1）依赖原库 MV Log 或提交时刷新，已降级为 REFRESH COMPLETE ON DEMAND 全量刷新"))
                                                     .arg(degradedList));
                        } else {
                            addUniqueNote(notes, QStringLiteral("已通过物化视图 IR 转换为目标方言全量刷新物化视图定义"));
                        }
                        escalateStatus(status, DdlConversionStatus::Warning);
                        const QString buildClause = mv.withNoData ? QStringLiteral("BUILD DEFERRED") : QStringLiteral("BUILD IMMEDIATE");
                        return QStringLiteral("CREATE MATERIALIZED VIEW %1%2\n%3 REFRESH COMPLETE ON DEMAND\nAS\n%4;")
                            .arg(qMv, colClause, buildClause, convertedQuery.trimmed());
                    }
                    if (targetKind == K::OceanBase) {
                        if (!mv.incrementalClauses.isEmpty()) {
                            addUniqueNote(notes, quesail::trText(QStringLiteral("物化视图刷新策略（%1）已降级为 OceanBase REFRESH COMPLETE ON DEMAND 全量刷新"))
                                                     .arg(degradedList));
                        } else {
                            addUniqueNote(notes, QStringLiteral("已转换为 OceanBase 物化视图定义（REFRESH COMPLETE ON DEMAND）"));
                        }
                        escalateStatus(status, DdlConversionStatus::Warning);
                        return QStringLiteral("CREATE MATERIALIZED VIEW %1%2\nREFRESH COMPLETE ON DEMAND\nAS\n%3;")
                            .arg(qMv, colClause, convertedQuery.trimmed());
                    }
                    // MySQL / MariaDB / SQLite lack native CREATE MATERIALIZED VIEW -> graceful fallback to CREATE VIEW
                    addUniqueNote(notes, quesail::trText(QStringLiteral("目标数据库不支持原生 MATERIALIZED VIEW，已降级为普通视图 (CREATE VIEW)%1"))
                                             .arg(degradedList.isEmpty() ? QString()
                                                                         : quesail::trText(QStringLiteral("，原刷新策略（%1）已忽略")).arg(degradedList)));
                    escalateStatus(status, DdlConversionStatus::Warning);
                    const QString createVerb = isSqliteFamily(targetKind)
                                                   ? QStringLiteral("CREATE VIEW")
                                                   : QStringLiteral("CREATE OR REPLACE VIEW");
                    return QStringLiteral("%1 %2%3 AS\n%4;")
                        .arg(createVerb, qMv, colClause, convertedQuery.trimmed());
                }
            }
        }

        const QString compilerInput = (kind == MigrationObjectKind::Table) ? migration_caps::normalizeSourceTableDdlDefaultsForTarget(trimmed, sourceKind, targetKind) : trimmed;
        compilerSucceeded = convertThroughCompilerIr(compilerInput) || convertThroughCompilerIr(compilerInput, false, true) || convertThroughCompilerIr(compilerInput, false, true, sql::compiler::ConversionMode::Portable);
        if (kind == MigrationObjectKind::Table) {
            QString baseTableDdl;
            QString detectedPartClause;
            const bool hasPartitionTail = stripPartitionAndStorageTail(trimmed, baseTableDdl, detectedPartClause);
            const bool incompatiblePartitionRemains =
                compilerSucceeded &&
                hasPartitionTail &&
                (isPostgresFamily(targetKind) || targetKind == K::Dameng ||
                 targetKind == K::OceanBase || targetKind == K::OceanBaseOracle) &&
                QRegularExpression(QStringLiteral("\\b(?:VALUES\\s+LESS\\s+THAN|VALUES\\s+IN|ON\\s+\\[)"),
                                   QRegularExpression::CaseInsensitiveOption)
                    .match(candidate)
                    .hasMatch();
            if (hasPartitionTail && (!compilerSucceeded || incompatiblePartitionRemains)) {
                if (convertThroughCompilerIr(baseTableDdl) ||
                    convertThroughCompilerIr(baseTableDdl, false, true) ||
                    convertThroughCompilerIr(baseTableDdl, false, true, sql::compiler::ConversionMode::Portable)) {
                    compilerSucceeded = true;
                    addUniqueNote(notes, quesail::trText(QStringLiteral("源表包含分区子句（%1），跨方言迁移已降级为标准普通表 DDL（不影响列定义、主键及数据完整性）；如需分区请按目标方言语法重建"))
                                             .arg(detectedPartClause));
                    escalateStatus(status, DdlConversionStatus::Warning);
                } else {
                    const QString fallbackDdl = buildPartitionDegradedTableDdl(baseTableDdl, sourceKind, targetKind, notes);
                    if (!fallbackDdl.isEmpty()) {
                        candidate = fallbackDdl;
                        compilerSucceeded = true;
                        addUniqueNote(notes, quesail::trText(QStringLiteral("源表包含分区子句（%1），跨方言迁移已通过表定义 IR 降级为标准普通表 DDL（不影响列定义、主键及数据完整性）；如需分区请按目标方言语法重建"))
                                                 .arg(detectedPartClause));
                        escalateStatus(status, DdlConversionStatus::Warning);
                    }
                }
            } else if (compilerSucceeded && hasPartitionTail &&
                       !candidate.contains(QStringLiteral("PARTITION"), Qt::CaseInsensitive)) {
                addUniqueNote(notes, quesail::trText(QStringLiteral("源表包含分区子句（%1），已在目标 DDL 中降级省略；如需分区请按目标方言语法重建"))
                                         .arg(detectedPartClause));
                escalateStatus(status, DdlConversionStatus::Warning);
            }
        }
        if (!compilerSucceeded && kind == MigrationObjectKind::View) {
            const auto view = parseViewDdlToIr(trimmed, sourceKind);
            if (!view.name.isEmpty()) {
                bool queryOk = convertThroughCompilerIr(view.query, true) ||
                               convertThroughCompilerIr(view.query, true, true);
                if (!queryOk) {
                    const QString normalizedQuery = lowerPortableQueryFunctionsForCompilerIr(
                        view.query, sourceKind, targetKind, notes, status);
                    if (!normalizedQuery.isEmpty() && normalizedQuery != view.query.trimmed()) {
                        queryOk = convertThroughCompilerIr(normalizedQuery, true, true);
                        if (!queryOk && migration_qrw::canEmitLoweredHierarchicalView(normalizedQuery, targetKind)) {
                            candidate = normalizedQuery; queryOk = true;
                        }
                    }
                }
                if (queryOk) {
                    candidate = renderViewFromIr(view, candidate, targetKind);
                    compilerSucceeded = !candidate.isEmpty();
                    if (view.schemaBound) {
                        addUniqueNote(notes, QStringLiteral("视图迁移后需核验源库的 SCHEMABINDING 依赖限制"));
                        escalateStatus(status, DdlConversionStatus::Warning);
                    }
                }
            }
        }
        if (!compilerSucceeded) {
            try {
                sql::compiler::ConversionOptions beOpts;
                if (const auto sp = compilerProfileFor(sourceKind))
                    beOpts.language.extension = sp->extension;
                sql::compiler::LanguageOptions beTl;
                beTl.extension = dstExt;
                beOpts.targetLanguage = beTl;
                beOpts.allowDamengReadOnlyQuery = (kind == MigrationObjectKind::View);
                beOpts.enableCanonicalFunctionMatrix = true;
                beOpts.maxModelBytes = 0;
                beOpts.mode = sql::compiler::ConversionMode::BestEffortAnnotated;
                const auto be = sql::compiler::convertSql(*srcDialect, *dstDialect, trimmed.toStdString(), beOpts);
                for (const auto &n : be.notes) {
                    if (notes.size() < 20 && !n.empty())
                        addUniqueNote(notes, QString::fromStdString(n));
                }
                for (const auto &outcome : be.statementOutcomes) {
                    for (const auto &d : outcome.diagnostics) {
                        if (notes.size() < 20 && !d.message.empty())
                            addUniqueNote(notes, QString::fromStdString(d.message));
                    }
                }
                if (be.statementOutcomes.size() > 1 && be.partial() &&
                    be.manualStatements == 0 && !be.sql.empty()) {
                    candidate = QString::fromStdString(be.sql).trimmed();
                    addUniqueNote(notes, quesail::trText(
                        QStringLiteral("统一 SQL 编译器已完成部分降级转换（等价 %1 条，降级 %2 条）"))
                        .arg(be.equivalentStatements)
                        .arg(be.degradedStatements));
                    escalateStatus(status, DdlConversionStatus::Degradable);
                    compilerSucceeded = true;
                }
            } catch (const std::exception &) {
            }
        }
    }

    if (compilerSucceeded && hasExecutableSqlTokens(candidate, targetKind))
        return (kind == MigrationObjectKind::Table) ? migration_caps::normalizeConvertedTableDdlForTarget(candidate, sourceKind, targetKind) : candidate;

    if (compilerFailure.isEmpty())
        addUniqueNote(notes, QStringLiteral("源对象无法完整表示为迁移 IR，请核验目标 DDL 后再执行"));
    else
        addUniqueNote(notes, quesail::trText(QStringLiteral("SQL 编译器无法生成目标定义：%1")).arg(compilerFailure));
    escalateStatus(status, DdlConversionStatus::ManualRequired);
    return {};
}

QString applyColumnLengthPolicyImpl(const QString &mappedType, DatabaseKind targetKind,
                                    const ColumnLengthPolicy &policy,
                                    const QString &tableColKey,
                                    QString *adjustmentNote,
                                    bool caseSensitive) {
    if (adjustmentNote)
        adjustmentNote->clear();

    const QString trimmed = mappedType.simplified();
    if (trimmed.isEmpty())
        return mappedType;

    // 1. Narrow integer / unsigned / NUMBER widening when enabled.
    if (policy.widenUnsignedAndNumber) {
        static const QRegularExpression intNumRx(
            QStringLiteral("^(TINYINT|SMALLINT|MEDIUMINT|INT|INTEGER|NUMBER)(?:\\s*\\(\\s*(\\d+)(?:\\s*,\\s*(\\d+))?\\s*\\))?(\\s+UNSIGNED)?$"),
            QRegularExpression::CaseInsensitiveOption);
        if (const auto im = intNumRx.match(trimmed); im.hasMatch()) {
            const QString base = im.captured(1).toUpper();
            const bool hasPrecision = !im.captured(2).isEmpty();
            const int prec = hasPrecision ? im.captured(2).toInt() : -1;
            const bool hasScale = !im.captured(3).isEmpty();
            const int scale = hasScale ? im.captured(3).toInt() : 0;
            const bool hasUnsigned = !im.captured(4).trimmed().isEmpty();

            QString widened;
            if (base == QLatin1String("TINYINT")) {
                if (!(hasPrecision && prec == 1 && !hasUnsigned))
                    widened = QStringLiteral("SMALLINT");
            } else if (base == QLatin1String("SMALLINT") || base == QLatin1String("MEDIUMINT")) {
                widened = QStringLiteral("INTEGER");
            } else if (base == QLatin1String("INT") || base == QLatin1String("INTEGER")) {
                if (hasUnsigned || !isSqliteFamily(targetKind))
                    widened = QStringLiteral("BIGINT");
            } else if (base == QLatin1String("NUMBER") && hasPrecision && (!hasScale || scale == 0)) {
                if (prec > 0 && prec <= 4)
                    widened = QStringLiteral("NUMBER(5)");
                else if (prec > 4 && prec <= 9)
                    widened = QStringLiteral("NUMBER(10)");
                else if (prec >= 10 && prec <= 18)
                    widened = QStringLiteral("NUMBER(19)");
            }

            if (!widened.isEmpty() && widened.compare(trimmed, Qt::CaseInsensitive) != 0) {
                if (adjustmentNote) {
                    *adjustmentNote = quesail::trText(QStringLiteral("数值类型放宽：%1 -> %2")).arg(trimmed, widened);
                }
                return widened;
            }
        }
    }

    // 2. Character / binary length policy and per-column overrides.
    const std::optional<int> overrideLen = findColumnLengthOverride(policy, tableColKey, caseSensitive);

    static const QRegularExpression strLenRx(
        QStringLiteral("^(VARCHAR2|NVARCHAR2|VARCHAR|NVARCHAR|CHAR|NCHAR|VARBINARY)(?:\\s*\\(\\s*(\\d+)(?:\\s+(CHAR|BYTE))?\\s*\\))?$"),
        QRegularExpression::CaseInsensitiveOption);
    const auto sm = strLenRx.match(trimmed);
    if (!sm.hasMatch()) {
        if (overrideLen.has_value()) {
            const QString upper = trimmed.toUpper();
            if ((upper == QLatin1String("TEXT") || upper == QLatin1String("CLOB") ||
                 upper == QLatin1String("LONGTEXT") || upper == QLatin1String("NVARCHAR(MAX)")) &&
                !isSqliteFamily(targetKind)) {
                const int hardCap = engineMaxInlineVarchar(targetKind, upper.startsWith(QLatin1Char('N')));
                if (*overrideLen <= hardCap) {
                    const QString baseKw = (isOracleFamily(targetKind) || targetKind == K::Dameng)
                                               ? QStringLiteral("VARCHAR2")
                                               : QStringLiteral("VARCHAR");
                    const QString res = QStringLiteral("%1(%2)").arg(baseKw).arg(*overrideLen);
                    if (adjustmentNote)
                        *adjustmentNote = quesail::trText(QStringLiteral("指定列长度覆盖：%1 -> %2")).arg(trimmed, res);
                    return res;
                }
            }
        }
        return trimmed;
    }

    const QString baseUpper = sm.captured(1).toUpper();
    const bool hasLen = !sm.captured(2).isEmpty();
    const int origLen = hasLen ? sm.captured(2).toInt() : 0;
    const QString unitSuffix = sm.captured(3).toUpper();

    const bool isBinary = (baseUpper == QLatin1String("VARBINARY"));
    const bool isCharFixed = (baseUpper == QLatin1String("CHAR") || baseUpper == QLatin1String("NCHAR"));
    const bool isNational = baseUpper.startsWith(QLatin1Char('N'));

    QString targetBase = baseUpper;
    if (isCharFixed && policy.widenCharToVarchar) {
        if (isOracleFamily(targetKind) || targetKind == K::Dameng)
            targetBase = isNational ? QStringLiteral("NVARCHAR2") : QStringLiteral("VARCHAR2");
        else if (isPostgresFamily(targetKind))
            targetBase = QStringLiteral("VARCHAR");
        else
            targetBase = isNational ? QStringLiteral("NVARCHAR") : QStringLiteral("VARCHAR");
    }

    const int hardCap = engineMaxInlineVarchar(targetKind, isNational);
    QString result = trimmed;

    if (overrideLen.has_value()) {
        int newLen = *overrideLen;
        if (!isBinary && policy.promoteOverLimitToText && newLen > hardCap) {
            result = targetLargeTextType(targetKind);
        } else {
            if (!isBinary && newLen > hardCap)
                newLen = hardCap;
            const QString suffix = (!unitSuffix.isEmpty() && (isOracleFamily(targetKind) || targetKind == K::Dameng))
                                       ? (QStringLiteral(" ") + unitSuffix)
                                       : QString{};
            result = QStringLiteral("%1(%2%3)").arg(targetBase).arg(newLen).arg(suffix);
        }
    } else if (hasLen && origLen > 0) {
        const double mult = qMax(0.1, policy.charLengthMultiplier);
        const int scaled = static_cast<int>(std::ceil(static_cast<double>(origLen) * mult));
        int expanded = qMax(policy.minVarcharLength, scaled);
        const int policyLimit = (policy.maxVarcharBeforeText > 0)
                                    ? qMin(policy.maxVarcharBeforeText, hardCap)
                                    : hardCap;
        if (!isBinary && policy.promoteOverLimitToText && expanded > policyLimit) {
            result = targetLargeTextType(targetKind);
        } else {
            if (!isBinary && expanded > hardCap)
                expanded = hardCap;
            const QString suffix = (!unitSuffix.isEmpty() && (isOracleFamily(targetKind) || targetKind == K::Dameng))
                                       ? (QStringLiteral(" ") + unitSuffix)
                                       : QString{};
            result = QStringLiteral("%1(%2%3)").arg(targetBase).arg(expanded).arg(suffix);
        }
    } else {
        if (policy.minVarcharLength > 0 && !isCharFixed) {
            const int policyLimit = (policy.maxVarcharBeforeText > 0)
                                        ? qMin(policy.maxVarcharBeforeText, hardCap)
                                        : hardCap;
            if (!isBinary && policy.promoteOverLimitToText && policy.minVarcharLength > policyLimit)
                result = targetLargeTextType(targetKind);
            else
                result = QStringLiteral("%1(%2)").arg(targetBase).arg(qMin(policy.minVarcharLength, hardCap));
        } else if (isCharFixed && policy.widenCharToVarchar) {
            result = targetBase;
        }
    }

    if (adjustmentNote && result.compare(trimmed, Qt::CaseInsensitive) != 0) {
        if (overrideLen.has_value())
            *adjustmentNote = quesail::trText(QStringLiteral("指定列长度覆盖：%1 -> %2")).arg(trimmed, result);
        else
            *adjustmentNote = quesail::trText(QStringLiteral("列长度策略调整：%1 -> %2")).arg(trimmed, result);
    }
    return result;
}

QString applyColumnLengthPolicy(const QString &mappedType, DatabaseKind targetKind,
                                const ColumnLengthPolicy &policy,
                                const QString &tableColKey,
                                QString *adjustmentNote) {
    return applyColumnLengthPolicyImpl(mappedType, targetKind, policy, tableColKey, adjustmentNote, false);
}

TableSplitDdl buildSplitTableDdl(const ConnectionProfile &target, const TableDefinition &def) {
    TableSplitDdl split;
    TableDefinition workDef = def;
    if (workDef.node.object.isEmpty() && !workDef.node.name.isEmpty())
        workDef.node.object = workDef.node.name;
    if (workDef.node.name.isEmpty() && !workDef.node.object.isEmpty()) workDef.node.name = workDef.node.object;
    workDef.node.kind = QStringLiteral("table");
    populateSplitTablePartitionDdl(target, workDef, split);

    const K k = target.driver;
    const auto caps = migration_caps::capabilitiesFor(k);
    const bool inlineConstraintsOnly = caps.inlineConstraintsOnly;
    const bool keepPkInline = migration_caps::splitTableShouldKeepPrimaryKeyInline(workDef, k);

    for (auto &obj : workDef.objects) {
        if (obj.kind == TableObjectKind::ForeignKey) {
            if (isSqliteFamily(k)) {
                obj.referenceSchema.clear();
                obj.referenceDatabase.clear();
            } else if (isMySqlFamily(k) || isAnalyticalMySql(k)) {
                if (obj.referenceSchema.trimmed().isEmpty()) {
                    obj.referenceSchema = !obj.referenceDatabase.trimmed().isEmpty()
                                              ? obj.referenceDatabase.trimmed()
                                              : workDef.node.database;
                }
            } else {
                if (obj.referenceSchema.trimmed().isEmpty() && !workDef.node.schema.trimmed().isEmpty())
                    obj.referenceSchema = workDef.node.schema;
            }
        }
    }

    // 1. Build S4-a baseTableSql
    TableDefinition baseDef = workDef;
    baseDef.exists = false;
    if (inlineConstraintsOnly) {
        QVector<TableObject> keptInline;
        keptInline.reserve(workDef.objects.size());
        for (const auto &obj : workDef.objects) {
            if (obj.kind == TableObjectKind::ForeignKey || obj.kind == TableObjectKind::Check || obj.constraint)
                keptInline.push_back(obj);
        }
        baseDef.objects = std::move(keptInline);
        if (k == K::ClickHouse || isAnalyticalMySql(k)) for (auto &col : baseDef.columns) if (col.primaryKey > 0) col.nullable = false;
        try {
            split.baseTableSql = createTableSql(target, baseDef).trimmed();
        } catch (const std::exception &) {
        }
    } else {
        baseDef.objects.clear();
        if (keepPkInline) {
            if (baseDef.primaryKeySystemGenerated || isSystemGeneratedConstraintName(k, baseDef.primaryKeyName))
                baseDef.primaryKeyName.clear();
        } else {
            baseDef.primaryKeyName.clear();
            for (auto &col : baseDef.columns) {
                if (col.primaryKey > 0) {
                    col.nullable = false;
                    col.primaryKey = 0;
                }
            }
        }
        try {
            split.baseTableSql = createTableSql(target, baseDef).trimmed();
        } catch (const std::exception &) {
        }
        if (!keepPkInline) {
            migration_caps::ensureInlineAutoIncrementKeySql(split.baseTableSql, workDef, k);

            // 2. Build S4-b primaryKeySql
            QVector<QPair<int, QString>> pkPairs;
            for (const auto &col : workDef.columns) {
                if (col.primaryKey > 0)
                    pkPairs.append({col.primaryKey, col.name});
            }
            std::stable_sort(pkPairs.begin(), pkPairs.end(),
                             [](const auto &a, const auto &b) { return a.first < b.first; });
            if (!pkPairs.isEmpty()) {
                QStringList pkCols;
                pkCols.reserve(pkPairs.size());
                for (const auto &p : pkPairs)
                    pkCols.append(p.second);
                const QString qualTable = tableQualifiedName(target, workDef.node);
                split.primaryKeySql = formatAddPrimaryKeySql(k, qualTable, workDef.primaryKeyName,
                                                             workDef.primaryKeySystemGenerated,
                                                             workDef.node.object, pkCols);
            }
        }
    }

    // 3. Build S6 indexes, CHECK/UNIQUE constraints, and FOREIGN KEYs
    TableDefinition existingStub = workDef;
    existingStub.exists = true;
    existingStub.objects.clear();

    for (const auto &rawObj : workDef.objects) {
        if (!rawObj.migrationIssue.isEmpty())
            continue;
        TableObject obj = rawObj;
        obj.originalName.clear();
        if (obj.kind == TableObjectKind::Trigger)
            continue;

        if (obj.kind == TableObjectKind::Index && !obj.constraint) {
            if (obj.expression.trimmed().isEmpty() && !obj.columns.isEmpty())
                obj.expression = formatIdentifierList(obj.columns, k);
            QStringList stmts;
            try {
                TableDefinition singleDef = existingStub;
                singleDef.objects = {obj};
                stmts = tableObjectCreates(target, existingStub, singleDef);
            } catch (const std::exception &) {
                // The sub-object plan records the failure from the native index renderer.
            }
            for (const QString &s : stmts) {
                if (!s.trimmed().isEmpty()) {
                    if (obj.unique)
                        split.uniqueIndexSqls.append(s.trimmed());
                    else
                        split.normalIndexSqls.append(s.trimmed());
                }
            }
        } else if (!inlineConstraintsOnly) {
            if (obj.kind == TableObjectKind::Index && obj.constraint &&
                obj.expression.trimmed().isEmpty() && !obj.columns.isEmpty()) {
                obj.expression = formatIdentifierList(obj.columns, k);
            }
            QStringList stmts;
            if (obj.systemGenerated || isSystemGeneratedConstraintName(k, obj.name)) {
                const QString fb = fallbackSplitObjectSql(target, workDef, obj);
                if (!fb.isEmpty()) stmts.append(fb);
            } else {
                try {
                    TableDefinition singleDef = existingStub;
                    singleDef.objects = {obj};
                    stmts = tableObjectCreates(target, existingStub, singleDef);
                } catch (const std::exception &) {
                    const QString fb = fallbackSplitObjectSql(target, workDef, obj);
                    if (!fb.isEmpty()) stmts.append(fb);
                }
            }
            for (const QString &s : stmts) {
                if (s.trimmed().isEmpty())
                    continue;
                if (obj.kind == TableObjectKind::ForeignKey)
                    split.foreignKeySqls.append(s.trimmed());
                else
                    split.constraintSqls.append(s.trimmed());
            }
        }
    }

    return split;
}

void populateTableSubObjects(const ConnectionProfile &source,
                             const ConnectionProfile &target,
                             MigrationObjectPlan &tableObj,
                             const QStringList &srcQualifiers,
                             const QString &targetSchema,
                             bool caseSensitive,
                             const TableDefinition *sourceDefOpt = nullptr) {
    if (tableObj.kind != MigrationObjectKind::Table)
        return;

    struct PreservedSubState {
        bool selected = true;
        bool manuallyEdited = false;
        QString editedDdl;
        QString sourceDdl;
    };
    QHash<QString, PreservedSubState> prevByKey;
    for (const auto &oldSub : tableObj.subObjects) {
        PreservedSubState ps;
        ps.selected = oldSub.selected;
        ps.manuallyEdited = oldSub.manuallyEdited;
        ps.editedDdl = oldSub.editedDdl;
        ps.sourceDdl = oldSub.sourceDdl;
        prevByKey.insert(oldSub.objectKey, ps);
    }

    TableDefinition workDef = tableObj.tablePlan.targetDefinition;
    if (workDef.node.object.isEmpty() && !workDef.node.name.isEmpty())
        workDef.node.object = workDef.node.name;
    if (workDef.node.name.isEmpty() && !workDef.node.object.isEmpty())
        workDef.node.name = workDef.node.object;
    if (workDef.node.object.isEmpty())
        workDef.node.object = workDef.node.name = tableObj.targetName.trimmed().isEmpty() ? tableObj.name : tableObj.targetName.trimmed();
    workDef.node.kind = QStringLiteral("table");

    const ConnectionProfile scopedDst = scopedProfileForSchema(target, targetSchema);
    const QString effTargetSchema = effectiveSchemaName(target, targetSchema);
    if (isMySqlFamily(target.driver)) {
        workDef.node.database = effTargetSchema;
        workDef.node.schema.clear();
    } else {
        workDef.node.database = scopedDst.database;
        workDef.node.schema = effTargetSchema;
    }

    const K dstKind = target.driver;
    const bool inlineConstraintsOnly = isSqliteFamily(dstKind) || dstKind == K::DuckDb;

    TableDefinition existingDstStub = workDef;
    existingDstStub.exists = true;
    existingDstStub.objects.clear();

    TableDefinition srcWorkDef;
    if (sourceDefOpt && !sourceDefOpt->columns.isEmpty()) {
        srcWorkDef = *sourceDefOpt;
    } else {
        srcWorkDef = workDef;
        srcWorkDef.node = tableObj.tablePlan.sourceTable;
        if (srcWorkDef.node.object.isEmpty())
            srcWorkDef.node.object = srcWorkDef.node.name = tableObj.name;
        srcWorkDef.node.kind = QStringLiteral("table");
        if (isMySqlFamily(source.driver)) {
            srcWorkDef.node.database = tableObj.schema;
            srcWorkDef.node.schema.clear();
        } else {
            srcWorkDef.node.database = source.database;
            srcWorkDef.node.schema = effectiveSchemaName(source, tableObj.schema);
        }
    }
    TableDefinition existingSrcStub = srcWorkDef;
    existingSrcStub.exists = true;
    existingSrcStub.objects.clear();

    auto renderSingleObjectSql = [](const ConnectionProfile &prof,
                                    const TableDefinition &stub,
                                    const TableDefinition &fullDef,
                                    const TableObject &obj,
                                    QString *renderIssue = nullptr) -> QString {
        TableObject normObj = obj;
        normObj.originalName.clear();
        if (normObj.kind == TableObjectKind::Index &&
            normObj.expression.trimmed().isEmpty() && !normObj.columns.isEmpty()) {
            normObj.expression = formatIdentifierList(normObj.columns, prof.driver);
        }
        QStringList stmts;
        if ((normObj.kind != TableObjectKind::Index || normObj.constraint) &&
            (normObj.systemGenerated || isSystemGeneratedConstraintName(prof.driver, normObj.name))) {
            const QString fb = fallbackSplitObjectSql(prof, fullDef, normObj);
            if (!fb.trimmed().isEmpty()) stmts.append(fb.trimmed());
        } else {
            try {
                TableDefinition singleDef = stub;
                singleDef.objects = {normObj};
                stmts = tableObjectCreates(prof, stub, singleDef);
            } catch (const std::exception &error) {
                if (renderIssue) *renderIssue = QString::fromUtf8(error.what());
            }
            if (stmts.isEmpty() && (normObj.kind != TableObjectKind::Index || normObj.constraint)) {
                const QString fb = fallbackSplitObjectSql(prof, fullDef, normObj);
                if (!fb.trimmed().isEmpty()) stmts.append(fb.trimmed());
            }
        }
        return stmts.join(QStringLiteral(";\n")).trimmed();
    };

    auto findMatchingSourceObj = [&](const TableObject &targetObj, int fallbackIdx) -> std::optional<TableObject> {
        if (!sourceDefOpt)
            return std::nullopt;
        const QString wantOrig = targetObj.originalName.trimmed().isEmpty() ? targetObj.name : targetObj.originalName;
        for (const auto &so : sourceDefOpt->objects) {
            if (so.kind == targetObj.kind && !wantOrig.isEmpty() &&
                so.name.compare(wantOrig, Qt::CaseInsensitive) == 0) {
                return so;
            }
        }
        if (fallbackIdx >= 0 && fallbackIdx < sourceDefOpt->objects.size() &&
            sourceDefOpt->objects[fallbackIdx].kind == targetObj.kind) {
            return sourceDefOpt->objects[fallbackIdx];
        }
        return std::nullopt;
    };

    QVector<TableSubObjectPlan> uniqueIndexes;
    QVector<TableSubObjectPlan> normalIndexes;
    QVector<TableSubObjectPlan> constraints;
    QVector<TableSubObjectPlan> foreignKeys;
    QSet<QString> seenSubKeys;

    for (int i = 0; i < workDef.objects.size(); ++i) {
        const TableObject &rawObj = workDef.objects[i];
        if (rawObj.kind == TableObjectKind::Trigger)
            continue;

        const bool isSecondaryIndex = (rawObj.kind == TableObjectKind::Index && !rawObj.constraint);
        if (inlineConstraintsOnly && !isSecondaryIndex)
            continue;

        MigrationObjectKind subKind = MigrationObjectKind::Index;
        if (rawObj.kind == TableObjectKind::ForeignKey)
            subKind = MigrationObjectKind::ForeignKey;
        else if (!isSecondaryIndex)
            subKind = MigrationObjectKind::Constraint;

        const QString srcObjName = !rawObj.originalName.trimmed().isEmpty()
                                       ? rawObj.originalName.trimmed()
                                       : (!rawObj.name.trimmed().isEmpty()
                                              ? rawObj.name.trimmed()
                                              : QStringLiteral("%1_%2").arg(migrationObjectKindKey(subKind)).arg(i + 1));
        const QString tgtObjName = !rawObj.name.trimmed().isEmpty() ? rawObj.name.trimmed() : srcObjName;

        QString subKey = makeObjectKey(subKind, tableObj.schema, tableObj.name + QLatin1Char('.') + srcObjName);
        if (seenSubKeys.contains(subKey))
            subKey += QStringLiteral("_%1").arg(i + 1);
        seenSubKeys.insert(subKey);

        std::optional<IndexMigrationDecision> indexDecision;
        QString migrationIssue = rawObj.migrationIssue;
        QString dstSql;
        QString degradedSql;
        if (isSecondaryIndex) {
            indexDecision = evaluateIndexMigration(rawObj, source.driver, target.driver, workDef.columns);
            if (indexDecision->disposition == ConversionDisposition::Equivalent ||
                indexDecision->disposition == ConversionDisposition::Compatible) {
                TableObject renderObj = rawObj;
                if (indexDecision->disposition == ConversionDisposition::Equivalent) {
                    renderObj.migrationIssue.clear();
                    renderObj.protectedReason.clear();
                }
                QString renderIssue;
                dstSql = renderSingleObjectSql(scopedDst, existingDstStub, workDef, renderObj, &renderIssue);
                if (dstSql.isEmpty()) {
                    if (migrationIssue.isEmpty())
                        migrationIssue = !indexDecision->reason.isEmpty()
                                             ? indexDecision->reason
                                             : (renderIssue.isEmpty() ? QStringLiteral("目标库未生成可执行的索引定义") : renderIssue);
                    indexDecision->disposition = ConversionDisposition::ManualRequired;
                    indexDecision->conversionStatus = DdlConversionStatus::ManualRequired;
                }
            } else if (indexDecision->disposition == ConversionDisposition::Degradable &&
                       indexDecision->canDegradeToBTree) {
                TableObject btreeObj = rawObj;
                btreeObj.method.clear();
                btreeObj.referenceColumns.clear();
                btreeObj.protectedReason.clear();
                btreeObj.migrationIssue.clear();
                if (!indexDecision->ir.keyColumns.isEmpty()) {
                    btreeObj.columns.clear();
                    for (const auto &kcol : indexDecision->ir.keyColumns)
                        btreeObj.columns.append(kcol.column);
                    btreeObj.expression = renderIndexKeysFromIr(indexDecision->ir.keyColumns, target.driver);
                }
                degradedSql = renderSingleObjectSql(scopedDst, existingDstStub, workDef, btreeObj);
                degradedSql = rewriteSchemaAndDatabaseReferences(
                    degradedSql, srcQualifiers, effTargetSchema, source.driver, target.driver, caseSensitive);
            }
            if (migrationIssue.isEmpty() && indexDecision->disposition != ConversionDisposition::Equivalent)
                migrationIssue = indexDecision->reason;
        } else {
            if (migrationIssue.isEmpty()) {
                QString renderIssue;
                dstSql = renderSingleObjectSql(scopedDst, existingDstStub, workDef, rawObj, &renderIssue);
            }
            if (dstSql.isEmpty() && migrationIssue.isEmpty())
                continue;
        }
        dstSql = rewriteSchemaAndDatabaseReferences(
            dstSql, srcQualifiers, effTargetSchema, source.driver, target.driver, caseSensitive);

        QString srcSql;
        if (const auto srcMatch = findMatchingSourceObj(rawObj, i)) {
            srcSql = renderSingleObjectSql(source, existingSrcStub, srcWorkDef, *srcMatch);
            if (srcSql.isEmpty() && srcMatch->kind == TableObjectKind::Index && !srcMatch->constraint)
                srcSql = renderSourceIndexFallbackSql(source, srcWorkDef, *srcMatch);
        } else if (!prevByKey.contains(subKey) || prevByKey.value(subKey).sourceDdl.trimmed().isEmpty()) {
            if (rawObj.kind == TableObjectKind::Index && !rawObj.constraint)
                srcSql = renderSourceIndexFallbackSql(source, srcWorkDef, rawObj);
        }

        TableSubObjectPlan sub;
        sub.objectKey = subKey;
        sub.parentTableKey = tableObj.objectKey;
        sub.schema = tableObj.schema;
        sub.tableName = tableObj.name;
        sub.name = srcObjName;
        sub.targetName = tgtObjName;
        sub.kind = subKind;
        sub.unique = (subKind == MigrationObjectKind::Index && rawObj.unique);
        sub.convertedDdl = dstSql;
        sub.degradedDdl = degradedSql;
        if (indexDecision) {
            sub.semanticAudit = indexDecision->audit;
            sub.expectedIndex = indexDecision->ir;
            sub.disposition = indexDecision->disposition;
            sub.indexStorageKind = indexDecision->ir.storageKind;
            sub.indexClustered = indexDecision->ir.clustered;
            sub.storageTypeLabel = indexDecision->storageLabel;
            sub.incompatibilityCategory = indexDecision->categoryLabel;
            sub.incompatibilityReason = !migrationIssue.isEmpty() ? migrationIssue : indexDecision->reason;
            sub.migrationImpact = indexDecision->impact;
            sub.migrationRecommendation = indexDecision->recommendation;
            sub.allowAiSuggestion = indexDecision->allowAiSuggestion;
            sub.conversionStatus = indexDecision->conversionStatus;

            if (sub.disposition == ConversionDisposition::Skippable ||
                sub.disposition == ConversionDisposition::Degradable) {
                sub.convertedDdl.clear();
                sub.conversionNotes.append(
                    quesail::trText(QStringLiteral("默认跳过 · %1")).arg(sub.incompatibilityCategory));
                sub.conversionNotes.append(quesail::trText(QStringLiteral("类型：%1")).arg(sub.storageTypeLabel));
                sub.conversionNotes.append(quesail::trText(QStringLiteral("原因：%1")).arg(sub.incompatibilityReason));
                if (!sub.migrationImpact.isEmpty())
                    sub.conversionNotes.append(quesail::trText(QStringLiteral("影响：%1")).arg(sub.migrationImpact));
                if (!sub.migrationRecommendation.isEmpty())
                    sub.conversionNotes.append(quesail::trText(QStringLiteral("建议：%1")).arg(sub.migrationRecommendation));
            } else if (!migrationIssue.isEmpty()) {
                sub.conversionNotes.append(migrationIssue);
            }
        } else if (!migrationIssue.isEmpty()) {
            sub.disposition = ConversionDisposition::ManualRequired;
            sub.conversionStatus = DdlConversionStatus::ManualRequired;
            sub.conversionNotes.append(migrationIssue);
        }

        if (indexDecision)
            addUniqueNote(sub.conversionNotes, semanticAuditSummary(sub.semanticAudit));

        if (prevByKey.contains(subKey)) {
            const auto &prev = prevByKey.value(subKey);
            sub.selected = prev.selected;
            sub.manuallyEdited = prev.manuallyEdited;
            sub.editedDdl = prev.editedDdl;
            sub.sourceDdl = !srcSql.isEmpty() ? srcSql : prev.sourceDdl;
            sub.manuallyEdited = sub.manuallyEdited && hasExecutableSqlTokens(sub.editedDdl, dstKind);
            if (sub.manuallyEdited)
                sub.conversionStatus = DdlConversionStatus::ManuallyEdited;
        } else {
            sub.sourceDdl = srcSql;
        }

        if (subKind == MigrationObjectKind::ForeignKey)
            foreignKeys.push_back(std::move(sub));
        else if (subKind == MigrationObjectKind::Constraint)
            constraints.push_back(std::move(sub));
        else if (sub.unique)
            uniqueIndexes.push_back(std::move(sub));
        else
            normalIndexes.push_back(std::move(sub));
    }

    QVector<TableSubObjectPlan> allSubs;
    allSubs.reserve(uniqueIndexes.size() + normalIndexes.size() + constraints.size() + foreignKeys.size());
    allSubs += uniqueIndexes;
    allSubs += normalIndexes;
    allSubs += constraints;
    allSubs += foreignKeys;
    tableObj.subObjects = std::move(allSubs);

    // Keep splitDdl synchronized with active sub-object DDLs (including manual edits)
    tableObj.splitDdl.uniqueIndexSqls.clear();
    tableObj.splitDdl.normalIndexSqls.clear();
    tableObj.splitDdl.constraintSqls.clear();
    tableObj.splitDdl.foreignKeySqls.clear();
    for (const auto &sub : tableObj.subObjects) {
        const QString activeSql = sub.activeTargetDdl().trimmed();
        if (activeSql.isEmpty())
            continue;
        if (sub.kind == MigrationObjectKind::ForeignKey)
            tableObj.splitDdl.foreignKeySqls.append(activeSql);
        else if (sub.kind == MigrationObjectKind::Constraint)
            tableObj.splitDdl.constraintSqls.append(activeSql);
        else if (sub.unique)
            tableObj.splitDdl.uniqueIndexSqls.append(activeSql);
        else
            tableObj.splitDdl.normalIndexSqls.append(activeSql);
    }
}

void reapplyColumnLengthPolicy(const ConnectionProfile &target, MigrationTaskPlan &plan,
                               const ColumnLengthPolicy &policy) {
    const ConnectionProfile scopedDst = scopedProfileForSchema(target, plan.targetSchema);
    const QString effSchema = effectiveSchemaName(target, plan.targetSchema);

    for (auto &obj : plan.objects) {
        if (obj.kind != MigrationObjectKind::Table)
            continue;

        auto &tp = obj.tablePlan;
        auto &cols = tp.targetDefinition.columns;
        if (cols.isEmpty())
            continue;

        if (tp.columnMappings.size() != cols.size()) {
            tp.columnMappings.clear();
            tp.columnMappings.reserve(cols.size());
            for (const auto &c : cols) {
                ColumnTypeMapping cm;
                cm.columnName = c.originalName.trimmed().isEmpty() ? c.name : c.originalName.trimmed();
                cm.targetColumnName = c.name;
                cm.sourceType = c.type;
                cm.targetType = c.type;
                cm.nullable = c.nullable;
                cm.primaryKey = c.primaryKey;
                tp.columnMappings.push_back(std::move(cm));
            }
        }

        for (int i = 0; i < cols.size(); ++i) {
            auto &col = cols[i];
            auto &cm = tp.columnMappings[i];
            if (cm.targetColumnName.trimmed().isEmpty())
                cm.targetColumnName = col.name;
            const QString effTargetCol = cm.effectiveTargetColumnName().trimmed();
            if (!effTargetCol.isEmpty())
                col.name = effTargetCol;

            const QString baseType = resolveBaseMappedTypeForPolicy(cm, col, target.driver);
            const QString srcColName = cm.columnName.trimmed().isEmpty() ? col.name : cm.columnName.trimmed();
            const QString tableColKey = obj.name + QLatin1Char('.') + srcColName;

            QString adjNote;
            QString nextType = applyColumnLengthPolicyImpl(
                baseType, target.driver, policy, tableColKey, &adjNote, plan.caseSensitiveMatching);
            if (adjNote.isEmpty() && col.name != srcColName) {
                const QString tgtKey = (obj.targetName.trimmed().isEmpty() ? obj.name : obj.targetName.trimmed()) +
                                       QLatin1Char('.') + col.name;
                nextType = applyColumnLengthPolicyImpl(
                    baseType, target.driver, policy, tgtKey, &adjNote, plan.caseSensitiveMatching);
            }
            if (col.autoIncrement && isSqliteFamily(target.driver))
                nextType = QStringLiteral("INTEGER");

            cm.targetType = nextType;
            col.type = nextType;

            if (!adjNote.isEmpty()) {
                addUniqueNote(obj.conversionNotes, quesail::trText(QStringLiteral("字段 %1: %2")).arg(col.name, adjNote));
                if (!obj.manuallyEdited)
                    escalateStatus(obj.conversionStatus, DdlConversionStatus::Warning);
            }
        }

        TableDefinition defForDdl = tp.targetDefinition;
        const QString effTargetName = obj.targetName.trimmed().isEmpty() ? obj.name : obj.targetName.trimmed();
        defForDdl.node.kind = QStringLiteral("table");
        defForDdl.node.object = defForDdl.node.name = effTargetName;
        if (isMySqlFamily(target.driver) || isAnalyticalMySql(target.driver)) {
            defForDdl.node.database = effSchema;
            defForDdl.node.schema.clear();
        } else {
            defForDdl.node.database = scopedDst.database;
            defForDdl.node.schema = effSchema;
        }
        tp.targetDefinition.node = defForDdl.node;
        tp.targetTable = defForDdl.node;

        try {
            tp.createTableDdl = createTableSql(scopedDst, defForDdl);
        } catch (const std::exception &) {
        }

        obj.splitDdl = buildSplitTableDdl(scopedDst, defForDdl);
        populateTableSubObjects(target, target, obj, collectSourceQualifiers(target, {plan.targetSchema}, effSchema),
                                plan.targetSchema, plan.caseSensitiveMatching, nullptr);

        if (!obj.manuallyEdited) {
            const QString stage2Ddl = composeStage2TableDdl(obj.splitDdl);
            if (!stage2Ddl.isEmpty())
                obj.convertedDdl = stage2Ddl;
            else if (!tp.createTableDdl.trimmed().isEmpty())
                obj.convertedDdl = tp.createTableDdl.trimmed();
        }

        const auto preview = buildTableDataSqlPreview(scopedDst, scopedDst, obj, plan.dataConflict);
        obj.previewInsertSql = preview.second;
    }
}

QStringList buildTriggerToggleSql(DatabaseKind driver, const QString &schema, const QString &tableName,
                                  const QString &triggerName, bool enable) {
    if (isMySqlFamily(driver) || isSqliteFamily(driver) || driver == K::DuckDb || driver == K::Unknown)
        return {};

    const QString trimmedSchema = schema.trimmed();
    const QString trimmedTable = tableName.trimmed();
    const QString trimmedTrigger = triggerName.trimmed();

    auto qualify = [&](const QString &name) -> QString {
        const QString qName = quoteIdentifier(name, driver);
        if (trimmedSchema.isEmpty())
            return qName;
        return quoteIdentifier(trimmedSchema, driver) + QLatin1Char('.') + qName;
    };

    if (isPostgresFamily(driver)) {
        if (trimmedTable.isEmpty())
            return {};
        const QString qualTable = qualify(trimmedTable);
        const QString trigRef = trimmedTrigger.isEmpty() ? QStringLiteral("ALL") : quoteIdentifier(trimmedTrigger, driver);
        return {QStringLiteral("ALTER TABLE %1 %2 TRIGGER %3")
                    .arg(qualTable, enable ? QStringLiteral("ENABLE") : QStringLiteral("DISABLE"), trigRef)};
    }

    if (isOracleFamily(driver) || driver == K::Dameng) {
        if (!trimmedTrigger.isEmpty()) {
            return {QStringLiteral("ALTER TRIGGER %1 %2")
                        .arg(qualify(trimmedTrigger), enable ? QStringLiteral("ENABLE") : QStringLiteral("DISABLE"))};
        }
        if (!trimmedTable.isEmpty()) {
            return {QStringLiteral("ALTER TABLE %1 %2 ALL TRIGGERS")
                        .arg(qualify(trimmedTable), enable ? QStringLiteral("ENABLE") : QStringLiteral("DISABLE"))};
        }
        return {};
    }

    if (driver == K::SQLServer) {
        if (trimmedTable.isEmpty())
            return {};
        const QString qualTable = qualify(trimmedTable);
        const QString trigRef = trimmedTrigger.isEmpty() ? QStringLiteral("ALL") : quoteIdentifier(trimmedTrigger, driver);
        return {QStringLiteral("%1 TRIGGER %2 ON %3")
                    .arg(enable ? QStringLiteral("ENABLE") : QStringLiteral("DISABLE"), trigRef, qualTable)};
    }

    return {};
}

QVector<DdlDiffLine> computeDdlLineDiff(const QString &sourceDdl, const QString &targetDdl) {
    QString normSrc = sourceDdl;
    normSrc.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    QString normDst = targetDdl;
    normDst.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));

    if (normSrc.isEmpty() && normDst.isEmpty())
        return {};

    const QStringList srcLines = normSrc.isEmpty() ? QStringList{} : normSrc.split(QLatin1Char('\n'));
    const QStringList dstLines = normDst.isEmpty() ? QStringList{} : normDst.split(QLatin1Char('\n'));

    const int m = srcLines.size();
    const int n = dstLines.size();

    // Trim matching prefix & suffix to keep DP compact.
    int prefix = 0;
    while (prefix < m && prefix < n && srcLines[prefix] == dstLines[prefix])
        ++prefix;

    int suffix = 0;
    while (suffix < (m - prefix) && suffix < (n - prefix) &&
           srcLines[m - 1 - suffix] == dstLines[n - 1 - suffix]) {
        ++suffix;
    }

    QVector<DdlDiffLine> out;
    out.reserve(qMax(m, n));

    for (int i = 0; i < prefix; ++i)
        out.push_back({i, i, DdlDiffKind::Unchanged, srcLines[i], dstLines[i]});

    const int midM = m - prefix - suffix;
    const int midN = n - prefix - suffix;

    struct RawOp {
        int sIdx = -1;
        int dIdx = -1;
        DdlDiffKind kind = DdlDiffKind::Unchanged;
    };
    QVector<RawOp> midOps;

    if (midM > 0 && midN > 0) {
        const qint64 cells = static_cast<qint64>(midM + 1) * static_cast<qint64>(midN + 1);
        if (cells <= 4000000) {
            QVector<int> dp((midM + 1) * (midN + 1), 0);
            const int stride = midN + 1;
            for (int i = midM - 1; i >= 0; --i) {
                for (int j = midN - 1; j >= 0; --j) {
                    if (srcLines[prefix + i] == dstLines[prefix + j]) {
                        dp[i * stride + j] = 1 + dp[(i + 1) * stride + (j + 1)];
                    } else {
                        const int down = dp[(i + 1) * stride + j];
                        const int right = dp[i * stride + (j + 1)];
                        dp[i * stride + j] = (down >= right) ? down : right;
                    }
                }
            }
            int i = 0, j = 0;
            while (i < midM && j < midN) {
                if (srcLines[prefix + i] == dstLines[prefix + j]) {
                    midOps.push_back({prefix + i, prefix + j, DdlDiffKind::Unchanged});
                    ++i;
                    ++j;
                } else if (dp[(i + 1) * stride + j] >= dp[i * stride + (j + 1)]) {
                    midOps.push_back({prefix + i, -1, DdlDiffKind::Removed});
                    ++i;
                } else {
                    midOps.push_back({-1, prefix + j, DdlDiffKind::Added});
                    ++j;
                }
            }
            while (i < midM) {
                midOps.push_back({prefix + i, -1, DdlDiffKind::Removed});
                ++i;
            }
            while (j < midN) {
                midOps.push_back({-1, prefix + j, DdlDiffKind::Added});
                ++j;
            }
        } else {
            // Bounded fallback for unusually massive DDLs
            for (int i = 0; i < midM; ++i)
                midOps.push_back({prefix + i, -1, DdlDiffKind::Removed});
            for (int j = 0; j < midN; ++j)
                midOps.push_back({-1, prefix + j, DdlDiffKind::Added});
        }
    } else {
        for (int i = 0; i < midM; ++i)
            midOps.push_back({prefix + i, -1, DdlDiffKind::Removed});
        for (int j = 0; j < midN; ++j)
            midOps.push_back({-1, prefix + j, DdlDiffKind::Added});
    }

    // Coalesce consecutive Removed + Added hunks into Modified pairs.
    int k = 0;
    while (k < midOps.size()) {
        if (midOps[k].kind == DdlDiffKind::Unchanged) {
            const int s = midOps[k].sIdx;
            const int d = midOps[k].dIdx;
            out.push_back({s, d, DdlDiffKind::Unchanged, srcLines[s], dstLines[d]});
            ++k;
            continue;
        }
        QVector<int> removed;
        QVector<int> added;
        while (k < midOps.size() && midOps[k].kind != DdlDiffKind::Unchanged) {
            if (midOps[k].kind == DdlDiffKind::Removed)
                removed.push_back(midOps[k].sIdx);
            else
                added.push_back(midOps[k].dIdx);
            ++k;
        }
        const int paired = qMin(removed.size(), added.size());
        for (int p = 0; p < paired; ++p) {
            out.push_back({removed[p], added[p], DdlDiffKind::Modified,
                           srcLines[removed[p]], dstLines[added[p]]});
        }
        for (int p = paired; p < removed.size(); ++p)
            out.push_back({removed[p], -1, DdlDiffKind::Removed, srcLines[removed[p]], {}});
        for (int p = paired; p < added.size(); ++p)
            out.push_back({-1, added[p], DdlDiffKind::Added, {}, dstLines[added[p]]});
    }

    for (int i = 0; i < suffix; ++i) {
        const int s = m - suffix + i;
        const int d = n - suffix + i;
        out.push_back({s, d, DdlDiffKind::Unchanged, srcLines[s], dstLines[d]});
    }

    return out;
}

QPair<QString, QString> buildTableDataSqlPreview(const ConnectionProfile &source,
                                                 const ConnectionProfile &target,
                                                 const MigrationObjectPlan &obj,
                                                 DataConflictPolicy dataConflict) {
    CatalogNode srcNode = obj.tablePlan.sourceTable;
    if (srcNode.object.isEmpty()) {
        srcNode.kind = QStringLiteral("table");
        srcNode.object = srcNode.name = obj.name;
        if (isMySqlFamily(source.driver))
            srcNode.database = effectiveSchemaName(source, obj.schema);
        else
            srcNode.schema = effectiveSchemaName(source, obj.schema);
    }
    CatalogNode dstNode = obj.tablePlan.targetTable;
    const QString tgtName = obj.targetName.trimmed().isEmpty() ? obj.name : obj.targetName.trimmed();
    if (dstNode.object.isEmpty()) {
        dstNode.kind = QStringLiteral("table");
        dstNode.object = dstNode.name = tgtName;
        if (isMySqlFamily(target.driver))
            dstNode.database = effectiveSchemaName(target, obj.schema);
        else
            dstNode.schema = effectiveSchemaName(target, obj.schema);
    } else {
        dstNode.object = dstNode.name = tgtName;
    }

    const ResolvedTransferColumns resolvedCols = resolveTransferColumns(
        obj, obj.tablePlan.targetDefinition, source.driver, target.driver, false);
    QStringList srcCols = resolvedCols.srcQuotedCols;
    const QStringList &dstCols = resolvedCols.dstQuotedCols;
    const QStringList &pkSrcCols = resolvedCols.srcPkQuoted;
    const QStringList &pkDstCols = resolvedCols.dstPkQuoted;

    if (srcCols.isEmpty()) {
        srcCols.append(QStringLiteral("*"));
    }

    const QString srcQualified = tableQualifiedName(source, srcNode);
    const QString dstQualified = tableQualifiedName(target, dstNode);

    QString selectSql = QStringLiteral("SELECT ") + srcCols.join(QStringLiteral(", ")) +
                        QStringLiteral(" FROM ") + srcQualified;
    if (!obj.whereFilter.trimmed().isEmpty())
        selectSql += QStringLiteral(" WHERE ") + obj.whereFilter.trimmed();
    if (!pkSrcCols.isEmpty())
        selectSql += QStringLiteral(" ORDER BY ") + pkSrcCols.join(QStringLiteral(", "));

    QString insertSql;
    if (dstCols.isEmpty()) {
        insertSql = QStringLiteral("INSERT INTO ") + dstQualified + QStringLiteral(" VALUES (?)");
        return {selectSql, insertSql};
    }

    QStringList placeholders;
    placeholders.reserve(dstCols.size());
    for (int i = 0; i < dstCols.size(); ++i)
        placeholders.append(QStringLiteral("?"));

    if (dataConflict == DataConflictPolicy::UpsertByPrimaryKey && !pkDstCols.isEmpty()) {
        QStringList nonPkAssignPg;
        QStringList nonPkAssignMysql;
        QStringList nonPkAssignMerge;
        for (const QString &dc : dstCols) {
            if (pkDstCols.contains(dc))
                continue;
            nonPkAssignPg.append(QStringLiteral("%1 = EXCLUDED.%1").arg(dc));
            nonPkAssignMysql.append(QStringLiteral("%1 = VALUES(%1)").arg(dc));
            nonPkAssignMerge.append(QStringLiteral("t.%1 = s.%1").arg(dc));
        }

        if (supportsOnConflictUpsert(target.driver)) {
            insertSql = QStringLiteral("INSERT INTO %1 (%2) VALUES (%3) ON CONFLICT (%4) %5")
                            .arg(dstQualified,
                                 dstCols.join(QStringLiteral(", ")),
                                 placeholders.join(QStringLiteral(", ")),
                                 pkDstCols.join(QStringLiteral(", ")),
                                 nonPkAssignPg.isEmpty()
                                     ? QStringLiteral("DO NOTHING")
                                     : QStringLiteral("DO UPDATE SET ") + nonPkAssignPg.join(QStringLiteral(", ")));
        } else if (isMySqlFamily(target.driver)) {
            const QString upd = nonPkAssignMysql.isEmpty()
                                    ? QStringLiteral("%1 = VALUES(%1)").arg(pkDstCols.first())
                                    : nonPkAssignMysql.join(QStringLiteral(", "));
            insertSql = QStringLiteral("INSERT INTO %1 (%2) VALUES (%3) ON DUPLICATE KEY UPDATE %4")
                            .arg(dstQualified,
                                 dstCols.join(QStringLiteral(", ")),
                                 placeholders.join(QStringLiteral(", ")),
                                 upd);
        } else {
            QStringList srcPairs;
            for (const QString &dc : dstCols)
                srcPairs.append(QStringLiteral("? AS %1").arg(dc));
            QStringList onParts;
            for (const QString &pk : pkDstCols)
                onParts.append(QStringLiteral("t.%1 = s.%1").arg(pk));
            QStringList srcRefs;
            for (const QString &dc : dstCols)
                srcRefs.append(QStringLiteral("s.%1").arg(dc));
            const QString usingSource = (isOracleFamily(target.driver) || target.driver == K::Dameng)
                                            ? QStringLiteral("SELECT %1 FROM DUAL").arg(srcPairs.join(QStringLiteral(", ")))
                                            : QStringLiteral("SELECT %1").arg(srcPairs.join(QStringLiteral(", ")));
            insertSql = QStringLiteral("MERGE INTO %1 t USING (%2) s ON (%3)")
                            .arg(dstQualified, usingSource, onParts.join(QStringLiteral(" AND ")));
            if (!nonPkAssignMerge.isEmpty())
                insertSql += QStringLiteral(" WHEN MATCHED THEN UPDATE SET ") + nonPkAssignMerge.join(QStringLiteral(", "));
            insertSql += QStringLiteral(" WHEN NOT MATCHED THEN INSERT (%1) VALUES (%2)")
                             .arg(dstCols.join(QStringLiteral(", ")), srcRefs.join(QStringLiteral(", ")));
        }
    } else {
        insertSql = QStringLiteral("INSERT INTO %1 (%2) VALUES (%3)")
                        .arg(dstQualified, dstCols.join(QStringLiteral(", ")), placeholders.join(QStringLiteral(", ")));
    }

    return {selectSql, insertSql};
}

QStringList buildRecordsetChunkPredicates(const MigrationObjectPlan &obj, DatabaseKind sourceDriver) {
    const QString col = obj.splitColumn.trimmed();
    const QString startStr = obj.splitRangeStart.trimmed();
    const QString endStr = obj.splitRangeEnd.trimmed();
    const int chunks = qBound(1, obj.splitChunkCount, 4096);

    if (col.isEmpty() || chunks <= 1 || startStr.isEmpty() || endStr.isEmpty())
        return {};

    const QString qCol = quoteIdentifier(col, sourceDriver);

    // 1. Integer range partitioning
    bool okInt1 = false, okInt2 = false;
    qint64 iStart = startStr.toLongLong(&okInt1);
    qint64 iEnd = endStr.toLongLong(&okInt2);
    if (okInt1 && okInt2) {
        if (iStart > iEnd)
            std::swap(iStart, iEnd);
        if (iStart == iEnd)
            return {QStringLiteral("%1 >= %2 AND %1 <= %3").arg(qCol).arg(iStart).arg(iEnd)};
        const qint64 span = iEnd - iStart;
        const int actualChunks = static_cast<int>(qMin<qint64>(chunks, span + 1));
        QStringList out;
        out.reserve(actualChunks);
        const qint64 step = span / actualChunks;
        const qint64 rem = span % actualChunks;
        qint64 cur = iStart;
        for (int i = 0; i < actualChunks; ++i) {
            const qint64 next = (i == actualChunks - 1) ? iEnd : (cur + step + (i < rem ? 1 : 0));
            const QString op = (i == actualChunks - 1) ? QStringLiteral("<=") : QStringLiteral("<");
            out.append(QStringLiteral("%1 >= %2 AND %1 %3 %4").arg(qCol).arg(cur).arg(op).arg(next));
            cur = next;
        }
        return out;
    }

    // 2. Floating-point range partitioning
    bool okDbl1 = false, okDbl2 = false;
    double dStart = startStr.toDouble(&okDbl1);
    double dEnd = endStr.toDouble(&okDbl2);
    if (okDbl1 && okDbl2 && std::isfinite(dStart) && std::isfinite(dEnd)) {
        if (dStart > dEnd)
            std::swap(dStart, dEnd);
        if (dStart == dEnd) {
            const QString lit = QString::number(dStart, 'g', 15);
            return {QStringLiteral("%1 >= %2 AND %1 <= %2").arg(qCol, lit)};
        }
        const double step = (dEnd - dStart) / static_cast<double>(chunks);
        QStringList out;
        out.reserve(chunks);
        for (int i = 0; i < chunks; ++i) {
            const double lo = dStart + static_cast<double>(i) * step;
            const double hi = (i == chunks - 1) ? dEnd : (dStart + static_cast<double>(i + 1) * step);
            const QString op = (i == chunks - 1) ? QStringLiteral("<=") : QStringLiteral("<");
            out.append(QStringLiteral("%1 >= %2 AND %1 %3 %4")
                           .arg(qCol, QString::number(lo, 'g', 15), op, QString::number(hi, 'g', 15)));
        }
        return out;
    }

    // 3. ISO Date range partitioning
    QDate dateStart = QDate::fromString(startStr, Qt::ISODate);
    QDate dateEnd = QDate::fromString(endStr, Qt::ISODate);
    if (dateStart.isValid() && dateEnd.isValid()) {
        if (dateStart > dateEnd)
            std::swap(dateStart, dateEnd);
        const qint64 days = dateStart.daysTo(dateEnd);
        if (days <= 0) {
            const QString s = sqlStringLiteral(dateStart.toString(Qt::ISODate), sourceDriver);
            return {QStringLiteral("%1 >= %2 AND %1 <= %2").arg(qCol, s)};
        }
        const int actualChunks = static_cast<int>(qMin<qint64>(chunks, days + 1));
        QStringList out;
        out.reserve(actualChunks);
        const qint64 step = days / actualChunks;
        const qint64 rem = days % actualChunks;
        QDate cur = dateStart;
        for (int i = 0; i < actualChunks; ++i) {
            const QDate next = (i == actualChunks - 1) ? dateEnd : cur.addDays(step + (i < rem ? 1 : 0));
            const QString op = (i == actualChunks - 1) ? QStringLiteral("<=") : QStringLiteral("<");
            out.append(QStringLiteral("%1 >= %2 AND %1 %3 %4")
                           .arg(qCol,
                                sqlStringLiteral(cur.toString(Qt::ISODate), sourceDriver),
                                op,
                                sqlStringLiteral(next.toString(Qt::ISODate), sourceDriver)));
            cur = next;
        }
        return out;
    }

    // 4. String fallback
    QString s1 = startStr;
    QString s2 = endStr;
    if (s1 > s2)
        std::swap(s1, s2);
    if (s1.size() == 1 && s2.size() == 1 && s1[0].unicode() < s2[0].unicode()) {
        const int c1 = s1[0].unicode();
        const int c2 = s2[0].unicode();
        const int span = c2 - c1;
        const int actualChunks = qMin(chunks, span + 1);
        QStringList out;
        out.reserve(actualChunks);
        const int step = span / actualChunks;
        const int rem = span % actualChunks;
        int cur = c1;
        for (int i = 0; i < actualChunks; ++i) {
            const int next = (i == actualChunks - 1) ? c2 : (cur + step + (i < rem ? 1 : 0));
            const QString op = (i == actualChunks - 1) ? QStringLiteral("<=") : QStringLiteral("<");
            out.append(QStringLiteral("%1 >= %2 AND %1 %3 %4")
                           .arg(qCol,
                                sqlStringLiteral(QString(QChar(cur)), sourceDriver),
                                op,
                                sqlStringLiteral(QString(QChar(next)), sourceDriver)));
            cur = next;
        }
        return out;
    }

    return {QStringLiteral("%1 >= %2 AND %1 <= %3")
                .arg(qCol, sqlStringLiteral(s1, sourceDriver), sqlStringLiteral(s2, sourceDriver))};
}


namespace {

void appendCommentedSqlBlock(QStringList &out, const QString &sql) {
    const QString trimmed = sql.trimmed();
    if (trimmed.isEmpty())
        return;
    const QStringList lines = trimmed.split(QLatin1Char('\n'));
    for (const QString &line : lines)
        out.append(QStringLiteral("-- ") + line);
}

QString ensureExecutableSqlSemicolon(const QString &sql) {
    QString out = sql.trimmed();
    if (!out.isEmpty() && !out.endsWith(QLatin1Char(';')))
        out.append(QLatin1Char(';'));
    return out;
}

const MigrationObjectPlan *findParentObjectPlan(const MigrationTaskPlan &plan,
                                                const QString &parentKeyHint,
                                                const QStringList &dependsOn,
                                                const QString &schema,
                                                const QString &objectName) {
    if (!parentKeyHint.trimmed().isEmpty()) {
        for (const auto &cand : plan.objects) {
            if (cand.objectKey == parentKeyHint)
                return &cand;
        }
    }
    if (objectName.startsWith(QStringLiteral("data:"), Qt::CaseInsensitive)) {
        const QStringList parts = objectName.split(QLatin1Char(':'));
        if (parts.size() >= 3) {
            const QString tblName = parts.mid(2).join(QLatin1Char(':'));
            for (const auto &cand : plan.objects) {
                if (cand.kind == MigrationObjectKind::Table &&
                    cand.name.compare(tblName, Qt::CaseInsensitive) == 0 &&
                    (parts[1].isEmpty() || cand.schema.compare(parts[1], Qt::CaseInsensitive) == 0)) {
                    return &cand;
                }
            }
        }
    }
    for (const QString &dep : dependsOn) {
        const QString depName = dep.contains(QLatin1Char('.')) ? dep.section(QLatin1Char('.'), -1) : dep;
        for (const auto &cand : plan.objects) {
            if (cand.kind == MigrationObjectKind::Table &&
                (cand.objectKey == dep || cand.name.compare(depName, Qt::CaseInsensitive) == 0)) {
                return &cand;
            }
        }
    }
    for (const auto &cand : plan.objects) {
        if (cand.kind == MigrationObjectKind::Table &&
            !cand.sourceDdl.trimmed().isEmpty() &&
            cand.name.compare(objectName, Qt::CaseInsensitive) == 0 &&
            (schema.isEmpty() || cand.schema.compare(schema, Qt::CaseInsensitive) == 0)) {
            return &cand;
        }
    }
    return nullptr;
}

} // namespace

QString exportFailedObjectsSql(const MigrationTaskPlan &plan, const QVector<MigrationErrorRecord> &errors,
                               const QSet<QString> &selectedKeys,
                               const FailedObjectExportContext &context) {
    QHash<QString, MigrationErrorRecord> errorByKey;
    QStringList orderedKeys;
    for (const auto &e : errors) {
        if (!selectedKeys.isEmpty() && !selectedKeys.contains(e.objectKey))
            continue;
        if (!errorByKey.contains(e.objectKey)) {
            errorByKey.insert(e.objectKey, e);
            orderedKeys.append(e.objectKey);
        }
    }

    QHash<QString, MigrationObjectResult> resultByKey;
    for (const auto &r : context.objectResults) {
        if (!r.objectKey.isEmpty() && !resultByKey.contains(r.objectKey))
            resultByKey.insert(r.objectKey, r);
    }

    // Also allow single-object export for selectedKeys whose failure came from DDL conversion / report warnings
    // without a runtime execution error entry.
    for (const QString &selKey : selectedKeys) {
        if (errorByKey.contains(selKey))
            continue;
        const auto resIt = resultByKey.constFind(selKey);
        MigrationErrorRecord synth;
        synth.objectKey = selKey;
        synth.phase = MigrationPhase::SchemaCreate;
        synth.category = MigrationErrorCategory::Syntax;
        if (resIt != resultByKey.cend()) {
            synth.schema = resIt->schema;
            synth.objectName = resIt->objectName;
            synth.kind = resIt->kind;
            synth.rawMessage = resIt->errorSummary;
            synth.failedSql = resIt->targetDdl;
        }
        bool foundInPlan = false;
        for (const auto &obj : plan.objects) {
            if (obj.objectKey == selKey) {
                foundInPlan = true;
                synth.schema = obj.schema;
                synth.objectName = obj.name;
                synth.kind = obj.kind;
                if (synth.failedSql.isEmpty())
                    synth.failedSql = obj.activeTargetDdl();
                if (synth.rawMessage.isEmpty() && !obj.conversionNotes.isEmpty())
                    synth.rawMessage = obj.conversionNotes.join(QStringLiteral("；"));
                break;
            }
            for (const auto &sub : obj.subObjects) {
                if (sub.objectKey == selKey) {
                    foundInPlan = true;
                    synth.schema = sub.schema;
                    synth.objectName = QStringLiteral("%1.%2").arg(obj.name, sub.name);
                    synth.kind = sub.kind;
                    if (synth.failedSql.isEmpty())
                        synth.failedSql = sub.activeTargetDdl();
                    if (synth.rawMessage.isEmpty() && !sub.conversionNotes.isEmpty())
                        synth.rawMessage = sub.conversionNotes.join(QStringLiteral("；"));
                    break;
                }
            }
            if (foundInPlan)
                break;
        }
        if (foundInPlan || resIt != resultByKey.cend()) {
            errorByKey.insert(selKey, synth);
            orderedKeys.append(selKey);
        }
    }

    if (orderedKeys.isEmpty())
        return {};

    const QString srcDesc = formatDbTypeAndVersion(context.sourceDriver, context.sourceVersion);
    const QString dstDesc = formatDbTypeAndVersion(context.targetDriver, context.targetVersion);

    struct ResolvedFailedEntry {
        QString key;
        QString schema;
        QString sourceName;
        QString targetName;
        MigrationObjectKind kind = MigrationObjectKind::Table;
        MigrationErrorRecord err;
        QString sourceDdl;
        QString parentLabel;
        QString parentSourceDdl;
        bool hasConversionInfo = false;
        DdlConversionStatus convStatus = DdlConversionStatus::AutoSuccess;
        QStringList convNotes;
        QString plannedTargetDdl;
    };

    QVector<ResolvedFailedEntry> entries;
    QSet<QString> seenKeys;

    auto resolveForPlanObject = [&](const MigrationObjectPlan &obj, const QString &key, const MigrationErrorRecord &err) {
        ResolvedFailedEntry item;
        item.key = key;
        item.schema = obj.schema;
        item.sourceName = obj.name;
        item.targetName = obj.targetName.isEmpty() ? obj.name : obj.targetName;
        item.kind = obj.kind;
        item.err = err;
        item.sourceDdl = obj.sourceDdl.trimmed();
        item.hasConversionInfo = true;
        item.convStatus = obj.conversionStatus;
        item.convNotes = obj.conversionNotes;
        item.plannedTargetDdl = obj.activeTargetDdl().trimmed();

        const auto repIt = resultByKey.constFind(key);
        const QString parentHint = repIt != resultByKey.cend() ? repIt->parentObjectKey : QString{};
        if (repIt != resultByKey.cend()) {
            if (item.sourceDdl.isEmpty())
                item.sourceDdl = repIt->sourceDdl.trimmed();
            if (item.plannedTargetDdl.isEmpty())
                item.plannedTargetDdl = repIt->targetDdl.trimmed();
        }
        if (item.sourceDdl.isEmpty()) {
            if (const auto *p = findParentObjectPlan(plan, parentHint, obj.dependsOn, obj.schema, obj.name)) {
                item.parentLabel = QStringLiteral("%1 %2").arg(
                    migrationObjectKindLabel(p->kind),
                    p->schema.isEmpty() ? p->name : QStringLiteral("%1.%2").arg(p->schema, p->name));
                item.parentSourceDdl = p->sourceDdl.trimmed();
            }
        }
        entries.push_back(std::move(item));
    };

    for (const auto &obj : plan.objects) {
        if (errorByKey.contains(obj.objectKey) && !seenKeys.contains(obj.objectKey)) {
            seenKeys.insert(obj.objectKey);
            resolveForPlanObject(obj, obj.objectKey, errorByKey.value(obj.objectKey));
        }

        const QString dataKey = QStringLiteral("data:%1:%2").arg(obj.schema, obj.name);
        if (errorByKey.contains(dataKey) && !seenKeys.contains(dataKey)) {
            seenKeys.insert(dataKey);
            const auto &err = errorByKey.value(dataKey);
            ResolvedFailedEntry item;
            item.key = dataKey;
            item.schema = obj.schema;
            item.sourceName = obj.name;
            item.targetName = obj.targetName.isEmpty() ? obj.name : obj.targetName;
            item.kind = MigrationObjectKind::TableData;
            item.err = err;
            item.parentLabel = QStringLiteral("%1 %2").arg(
                migrationObjectKindLabel(obj.kind),
                obj.schema.isEmpty() ? obj.name : QStringLiteral("%1.%2").arg(obj.schema, obj.name));
            item.parentSourceDdl = obj.sourceDdl.trimmed();
            item.plannedTargetDdl = obj.previewInsertSql.trimmed();
            if (item.plannedTargetDdl.isEmpty())
                item.plannedTargetDdl = err.failedSql.trimmed();
            entries.push_back(std::move(item));
        }

        for (const auto &sub : obj.subObjects) {
            if (!errorByKey.contains(sub.objectKey) || seenKeys.contains(sub.objectKey))
                continue;
            seenKeys.insert(sub.objectKey);
            const auto &err = errorByKey.value(sub.objectKey);
            ResolvedFailedEntry item;
            item.key = sub.objectKey;
            item.schema = obj.schema;
            item.sourceName = QStringLiteral("%1.%2").arg(obj.name, sub.name);
            item.targetName = QStringLiteral("%1.%2").arg(
                obj.targetName.isEmpty() ? obj.name : obj.targetName,
                sub.targetName.isEmpty() ? sub.name : sub.targetName);
            item.kind = sub.kind;
            item.err = err;
            item.sourceDdl = sub.sourceDdl.trimmed();
            item.parentLabel = QStringLiteral("%1 %2").arg(
                migrationObjectKindLabel(obj.kind),
                obj.schema.isEmpty() ? obj.name : QStringLiteral("%1.%2").arg(obj.schema, obj.name));
            item.parentSourceDdl = obj.sourceDdl.trimmed();
            item.hasConversionInfo = true;
            item.convStatus = sub.conversionStatus;
            item.convNotes = sub.conversionNotes;
            item.plannedTargetDdl = sub.activeTargetDdl().trimmed();
            const auto repIt = resultByKey.constFind(sub.objectKey);
            if (repIt != resultByKey.cend()) {
                if (item.sourceDdl.isEmpty())
                    item.sourceDdl = repIt->sourceDdl.trimmed();
                if (item.plannedTargetDdl.isEmpty())
                    item.plannedTargetDdl = repIt->targetDdl.trimmed();
            }
            entries.push_back(std::move(item));
        }
    }

    for (const QString &key : orderedKeys) {
        if (seenKeys.contains(key))
            continue;
        seenKeys.insert(key);
        const auto &err = errorByKey.value(key);
        ResolvedFailedEntry item;
        item.key = key;
        item.schema = err.schema;
        item.sourceName = err.objectName.isEmpty() ? key : err.objectName;
        item.targetName = item.sourceName;
        item.kind = err.kind;
        item.err = err;
        item.plannedTargetDdl = err.failedSql.trimmed();

        const auto repIt = resultByKey.constFind(key);
        const QString parentHint = repIt != resultByKey.cend() ? repIt->parentObjectKey : QString{};
        if (repIt != resultByKey.cend()) {
            item.sourceDdl = repIt->sourceDdl.trimmed();
            if (!repIt->targetDdl.trimmed().isEmpty())
                item.plannedTargetDdl = repIt->targetDdl.trimmed();
            if (!repIt->targetName.trimmed().isEmpty())
                item.targetName = repIt->targetName.trimmed();
        }
        if (item.sourceDdl.isEmpty()) {
            if (const auto *p = findParentObjectPlan(plan, parentHint, {}, err.schema, key.startsWith(QStringLiteral("data:")) ? key : err.objectName)) {
                item.parentLabel = QStringLiteral("%1 %2").arg(
                    migrationObjectKindLabel(p->kind),
                    p->schema.isEmpty() ? p->name : QStringLiteral("%1.%2").arg(p->schema, p->name));
                item.parentSourceDdl = p->sourceDdl.trimmed();
            }
        }
        entries.push_back(std::move(item));
    }

    QStringList blocks;
    QStringList header;
    header << QStringLiteral("-- ======================================================================");
    header << QStringLiteral("-- Quesail 跨库迁移失败对象诊断与修复 SQL 导出");
    header << quesail::trText(QStringLiteral("-- 导出范围: %1（共 %2 个对象）"))
                  .arg(selectedKeys.size() == 1 ? QStringLiteral("单对象导出") : QStringLiteral("批量导出"))
                  .arg(entries.size());
    header << quesail::trText(QStringLiteral("-- 导出时间 (UTC): %1")).arg(QDateTime::currentDateTimeUtc().toString(Qt::ISODate));
    header << quesail::trText(QStringLiteral("-- 源库类型与版本: %1")).arg(srcDesc);
    header << quesail::trText(QStringLiteral("-- 目标库类型与版本: %1")).arg(dstDesc);
    header << QStringLiteral("-- ======================================================================");
    blocks.append(header.join(QLatin1Char('\n')));
    if (const QString ctxSql = buildExportSessionContextSql(context.targetDriver, plan.targetSchema, plan.targetDatabase); !ctxSql.isEmpty())
        blocks.append(ctxSql + QLatin1Char(';'));

    for (int i = 0; i < entries.size(); ++i) {
        const auto &item = entries[i];
        const QString fullSrc = item.schema.isEmpty() ? item.sourceName : QStringLiteral("%1.%2").arg(item.schema, item.sourceName);
        const QString tgtSch = plan.targetSchema.trimmed().isEmpty() ? item.schema : plan.targetSchema.trimmed();
        const QString fullDst = tgtSch.isEmpty() ? item.targetName : QStringLiteral("%1.%2").arg(tgtSch, item.targetName);

        QStringList b;
        b << QStringLiteral("-- ----------------------------------------------------------------------");
        b << quesail::trText(QStringLiteral("-- 失败对象 #%1: %2 -> %3")).arg(i + 1).arg(fullSrc, fullDst);
        b << quesail::trText(QStringLiteral("-- 源库类型与版本: %1")).arg(srcDesc);
        b << quesail::trText(QStringLiteral("-- 目标库类型与版本: %1")).arg(dstDesc);
        b << quesail::trText(QStringLiteral("-- 对象类型: %1 (%2)")).arg(migrationObjectKindLabel(item.kind), migrationStageShortLabel(migrationStageForKind(item.kind)));
        b << quesail::trText(QStringLiteral("-- 失败阶段: %1 | 错误分类: %2%3"))
                 .arg(migrationPhaseLabel(item.err.phase),
                      migrationErrorCategoryLabel(item.err.category),
                      item.err.errorCode.isEmpty() ? QString{} : quesail::trText(QStringLiteral(" | 错误码: %1")).arg(item.err.errorCode));
        if (!item.parentLabel.isEmpty() && !item.sourceDdl.isEmpty())
            b << quesail::trText(QStringLiteral("-- 所属父对象: %1")).arg(item.parentLabel);

        b << QStringLiteral("--");
        b << QStringLiteral("-- [源对象 DDL]");
        if (!item.sourceDdl.isEmpty()) {
            appendCommentedSqlBlock(b, item.sourceDdl);
        } else {
            b << QStringLiteral("-- (源对象无独立 DDL 语句)");
            if (!item.parentLabel.isEmpty()) {
                b << quesail::trText(QStringLiteral("-- 所属父对象: %1")).arg(item.parentLabel);
                b << QStringLiteral("-- [父对象源库 DDL]");
                if (!item.parentSourceDdl.isEmpty())
                    appendCommentedSqlBlock(b, item.parentSourceDdl);
                else
                    b << QStringLiteral("-- (父对象未采集到源库 DDL)");
            } else {
                b << QStringLiteral("-- (未关联到所属父对象或父对象 DDL)");
            }
        }

        // Target DDL conversion status & failure reason
        const bool isDataRow = (item.kind == MigrationObjectKind::TableData);
        const bool notesSayUnsupported =
            std::any_of(item.convNotes.cbegin(), item.convNotes.cend(), [](const QString &n) {
                return n.contains(QStringLiteral("不支持")) ||
                       n.contains(QStringLiteral("不能转换")) ||
                       n.contains(QStringLiteral("无法"));
            });
        QString conversionConclusion;
        if (isDataRow) {
            conversionConclusion = QStringLiteral("表数据行迁移（使用目标库 INSERT/UPSERT 语句模板）");
        } else if (item.hasConversionInfo && item.convStatus == DdlConversionStatus::Skippable) {
            conversionConclusion = QStringLiteral("已跳过（物理存储能力不兼容，不影响表结构与数据完整性）");
        } else if (item.hasConversionInfo && item.convStatus == DdlConversionStatus::Degradable) {
            conversionConclusion = QStringLiteral("可降级（未确认降级方案，默认跳过或采用替代索引）");
        } else if (item.hasConversionInfo && item.convStatus == DdlConversionStatus::ManualRequired &&
                   (item.plannedTargetDdl.isEmpty() || notesSayUnsupported)) {
            conversionConclusion = QStringLiteral("不能转换（目标库不支持或无直接等价语法）");
        } else if (item.hasConversionInfo && item.convStatus == DdlConversionStatus::ManualRequired) {
            conversionConclusion = QStringLiteral("转换失败（存在不兼容语法，需人工改写）");
        } else if (item.plannedTargetDdl.isEmpty() && item.err.failedSql.trimmed().isEmpty()) {
            conversionConclusion = QStringLiteral("转换失败（未能生成目标库可执行 DDL）");
        } else if (item.hasConversionInfo && item.convStatus == DdlConversionStatus::Warning) {
            conversionConclusion = QStringLiteral("转换存在告警/部分不兼容（已生成目标库参考 DDL，执行可能受影响）");
        } else if (item.hasConversionInfo && item.convStatus == DdlConversionStatus::ManuallyEdited) {
            conversionConclusion = QStringLiteral("已人工编辑目标库 DDL（目标库执行失败）");
        } else {
            conversionConclusion = QStringLiteral("DDL 转换完成（在目标库执行阶段失败）");
        }

        b << QStringLiteral("--");
        b << QStringLiteral("-- [目标库 DDL 转换失败 / 不能转换原因]");
        b << quesail::trText(QStringLiteral("-- 转换状态: %1")).arg(conversionConclusion);
        if (!item.convNotes.isEmpty()) {
            for (const QString &note : item.convNotes)
                b << QStringLiteral("--   - %1").arg(note.simplified());
        } else if (item.hasConversionInfo && item.convStatus == DdlConversionStatus::ManualRequired) {
            b << quesail::trText(QStringLiteral("--   - 源方言结构在目标库 %1 中无法自动等价转换，请人工重写")).arg(dstDesc);
        }

        if (!item.err.rawMessage.trimmed().isEmpty()) {
            b << QStringLiteral("-- [目标库执行错误详情]");
            const QStringList errLines = item.err.rawMessage.trimmed().split(QLatin1Char('\n'));
            for (const QString &el : errLines)
                b << QStringLiteral("--   %1").arg(el);
            if (!item.err.suggestedAction.trimmed().isEmpty())
                b << quesail::trText(QStringLiteral("--   建议操作: %1")).arg(item.err.suggestedAction.trimmed());
        }

        QStringList aiDiagLines;
        for (const QString &note : item.convNotes) {
            const QString n = note.trimmed();
            if (n.contains(QStringLiteral("AI")) ||
                n.contains(QStringLiteral("架构降级")) ||
                n.contains(QStringLiteral("远程 LLM")))
                aiDiagLines << n;
        }
        aiDiagLines.removeDuplicates();
        if (!aiDiagLines.isEmpty() || !item.err.suggestedAction.trimmed().isEmpty()) {
            b << QStringLiteral("-- [AI 转换 / 精修诊断]");
            if (!item.err.suggestedAction.trimmed().isEmpty())
                b << quesail::trText(QStringLiteral("--   干预状态与根因: %1")).arg(item.err.suggestedAction.trimmed());
            for (const QString &line : aiDiagLines)
                b << QStringLiteral("--   - %1").arg(line.simplified());
        }

        const QString execPlanned = ensureExecutableSqlSemicolon(item.plannedTargetDdl);
        const QString execFailed = ensureExecutableSqlSemicolon(item.err.failedSql);
        if (!execFailed.isEmpty() && !execPlanned.isEmpty() && execFailed != execPlanned) {
            b << QStringLiteral("--");
            b << QStringLiteral("-- [失败时实际执行的 SQL]");
            appendCommentedSqlBlock(b, execFailed);
        }

        b << QStringLiteral("--");
        b << QStringLiteral("-- [将要执行的目标库 DDL / SQL]");
        if (!execPlanned.isEmpty()) {
            b << execPlanned;
        } else if (!execFailed.isEmpty()) {
            b << execFailed;
        } else {
            b << QStringLiteral("-- (无将要执行的目标库 DDL：该对象不能转换或未能生成目标 SQL)");
        }

        blocks.append(b.join(QLatin1Char('\n')));
    }

    return blocks.join(QStringLiteral("\n\n")) + QLatin1Char('\n');
}

QJsonArray buildAiRoutineConversionMessages(const AiConversionContext &ctx) {
    const UiLanguage uiLang = currentUiLanguage();
    const QString uiLangCode = uiLanguageKey(uiLang);
    const QString uiLangName = uiLanguageLabel(uiLang);
    const QString systemPrompt = QStringLiteral(
        "你是资深异构数据库迁移与 SQL/PLSQL 专家。请将源库例程/触发器/视图定义转换为目标数据库方言。\n"
        "严格要求：\n"
        "1. 保持业务逻辑、参数语义、空值行为和事务边界等价；\n"
        "2. 只输出单个 JSON 对象，不要包含额外解释，结构如下：\n"
        "{\n"
        "  \"converted_code\": \"目标库完整可执行 DDL\",\n"
        "  \"changes\": [{\"source_snippet\": \"原片段\", \"target_snippet\": \"目标片段\", \"reason\": \"修改原因\"}],\n"
        "  \"risks\": [\"潜在行为差异或人工注意事项\"],\n"
        "  \"confidence\": \"高\" | \"中\" | \"低\"\n"
        "}") +
        QStringLiteral("\nCurrent Quesail UI language: %1 (%2). Write changes[].reason and risks[] in this UI language.")
            .arg(uiLangName, uiLangCode);

    QJsonObject userPayload;
    userPayload.insert(QStringLiteral("uiLanguage"), uiLangCode);
    userPayload.insert(QStringLiteral("uiLanguageName"), uiLangName);
    userPayload.insert(QStringLiteral("sourceDialect"), databaseKindName(ctx.sourceKind));
    userPayload.insert(QStringLiteral("sourceVersion"), ctx.sourceVersion);
    userPayload.insert(QStringLiteral("targetDialect"), databaseKindName(ctx.targetKind));
    userPayload.insert(QStringLiteral("targetVersion"), ctx.targetVersion);
    userPayload.insert(QStringLiteral("objectKind"), migrationObjectKindKey(ctx.kind));
    userPayload.insert(QStringLiteral("schema"), ctx.schema);
    userPayload.insert(QStringLiteral("objectName"), ctx.objectName);
    userPayload.insert(QStringLiteral("callsObjects"), QJsonArray::fromStringList(ctx.callsObjects));
    userPayload.insert(QStringLiteral("calledByObjects"), QJsonArray::fromStringList(ctx.calledByObjects));
    userPayload.insert(QStringLiteral("knownRuleNotes"), QJsonArray::fromStringList(ctx.knownRuleNotes));
    userPayload.insert(QStringLiteral("sourceDdl"), ctx.sourceDdl);
    if (!ctx.previousCompileError.trimmed().isEmpty()) {
        userPayload.insert(QStringLiteral("previousAttemptDdl"), ctx.previousAttemptDdl);
        userPayload.insert(QStringLiteral("previousCompileError"), ctx.previousCompileError);
        userPayload.insert(QStringLiteral("instruction"),
                           QStringLiteral("上一次生成的代码在目标库编译失败，请结合编译报错修正目标 DDL。"));
    }

    QJsonArray messages;
    messages.append(QJsonObject{
        {QStringLiteral("role"), QStringLiteral("system")},
        {QStringLiteral("content"), systemPrompt}
    });
    messages.append(QJsonObject{
        {QStringLiteral("role"), QStringLiteral("user")},
        {QStringLiteral("content"), QString::fromUtf8(QJsonDocument(userPayload).toJson(QJsonDocument::Indented))}
    });
    return messages;
}

bool parseAiRoutineConversionResponse(const QString &rawText, AiConversionSuggestion &out) {
    out = AiConversionSuggestion{};
    out.rawResponse = rawText;

    const QString trimmed = rawText.trimmed();
    if (trimmed.isEmpty())
        return false;

    auto tryParseJsonObj = [&](const QString &jsonCandidate) -> bool {
        const QJsonDocument doc = QJsonDocument::fromJson(jsonCandidate.toUtf8());
        if (!doc.isObject())
            return false;
        const QJsonObject obj = doc.object();
        QString code = obj.value(QStringLiteral("converted_code")).toString();
        if (code.isEmpty())
            code = obj.value(QStringLiteral("convertedCode")).toString();
        if (code.isEmpty())
            code = obj.value(QStringLiteral("sql")).toString();
        if (code.trimmed().isEmpty())
            return false;

        out.convertedCode = code.trimmed();
        for (const auto &chVal : obj.value(QStringLiteral("changes")).toArray()) {
            const QJsonObject chObj = chVal.toObject();
            AiConversionChange ch;
            ch.sourceSnippet = chObj.value(QStringLiteral("source_snippet")).toString();
            if (ch.sourceSnippet.isEmpty())
                ch.sourceSnippet = chObj.value(QStringLiteral("sourceSnippet")).toString();
            ch.targetSnippet = chObj.value(QStringLiteral("target_snippet")).toString();
            if (ch.targetSnippet.isEmpty())
                ch.targetSnippet = chObj.value(QStringLiteral("targetSnippet")).toString();
            ch.reason = chObj.value(QStringLiteral("reason")).toString();
            ch.accepted = true;
            if (!ch.sourceSnippet.isEmpty() || !ch.targetSnippet.isEmpty() || !ch.reason.isEmpty())
                out.changes.push_back(std::move(ch));
        }
        for (const auto &rVal : obj.value(QStringLiteral("risks")).toArray()) {
            const QString r = rVal.toString().trimmed();
            if (!r.isEmpty())
                out.risks.append(r);
        }
        const QString conf = obj.value(QStringLiteral("confidence")).toString().trimmed();
        if (conf == QStringLiteral("高") || conf == QStringLiteral("中") || conf == QStringLiteral("低"))
            out.confidence = conf;
        else if (conf.compare(QStringLiteral("high"), Qt::CaseInsensitive) == 0)
            out.confidence = QStringLiteral("高");
        else if (conf.compare(QStringLiteral("low"), Qt::CaseInsensitive) == 0)
            out.confidence = QStringLiteral("低");
        else
            out.confidence = QStringLiteral("中");
        return true;
    };

    if (tryParseJsonObj(trimmed))
        return true;

    static const QRegularExpression jsonFenceRx(QStringLiteral("```(?:json)?\\s*\\n([\\s\\S]*?)\\n```"),
                                                QRegularExpression::CaseInsensitiveOption);
    if (const auto m = jsonFenceRx.match(trimmed); m.hasMatch()) {
        if (tryParseJsonObj(m.captured(1).trimmed()))
            return true;
    }

    const int firstBrace = trimmed.indexOf(QLatin1Char('{'));
    const int lastBrace = trimmed.lastIndexOf(QLatin1Char('}'));
    if (firstBrace >= 0 && lastBrace > firstBrace) {
        if (tryParseJsonObj(trimmed.mid(firstBrace, lastBrace - firstBrace + 1)))
            return true;
    }

    static const QRegularExpression sqlFenceRx(QStringLiteral("```(?:sql)?\\s*\\n([\\s\\S]*?)\\n```"),
                                               QRegularExpression::CaseInsensitiveOption);
    if (const auto m = sqlFenceRx.match(trimmed); m.hasMatch()) {
        const QString sql = m.captured(1).trimmed();
        if (!sql.isEmpty()) {
            out.convertedCode = sql;
            out.confidence = QStringLiteral("低");
            out.risks << QStringLiteral("模型返回纯 SQL 代码块而非结构化 JSON，请人工复核");
            return true;
        }
    }

    return false;
}

AiConversionSuggestion runRuleBasedRoutineConversion(const AiConversionContext &ctx) {
    AiConversionSuggestion out;
    DdlConversionStatus status = DdlConversionStatus::AutoSuccess;
    out.convertedCode = convertObjectDdl(ctx.sourceDdl, ctx.kind, ctx.sourceKind, ctx.targetKind, out.risks, status);
    if (!out.convertedCode.isEmpty() && out.convertedCode != ctx.sourceDdl.trimmed()) {
        out.changes.push_back({ctx.sourceDdl.left(120), out.convertedCode.left(120),
                               QStringLiteral("通过迁移 IR 生成目标对象定义"), true});
    }
    if (status == DdlConversionStatus::ManualRequired || out.convertedCode.isEmpty())
        out.confidence = QStringLiteral("低");
    else if (status == DdlConversionStatus::Warning)
        out.confidence = QStringLiteral("中");
    else
        out.confidence = QStringLiteral("高");
    return out;
}


} // namespace quesail
