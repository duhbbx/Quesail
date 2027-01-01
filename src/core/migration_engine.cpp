#include "migration_engine_internal.hpp"
#include "migration_procedural_lower.hpp"
#include "migration_query_rewrite.hpp"
#include "value_normalize.hpp"
#include "quesail/er_model.hpp"

namespace quesail {
namespace migration_detail {

bool isPostgresFamily(DatabaseKind kind) {
    return usesPostgresCompatibleSql(kind) || isDistributedPostgres(kind) ||
           usesPostgresCatalogDdl(kind) || kind == K::Doltgres;
}

bool isSqliteFamily(DatabaseKind kind) {
    return kind == K::SQLite || usesRemoteSqliteDialect(kind);
}

bool isOracleFamily(DatabaseKind kind) {
    return usesOracleSql(kind) || kind == K::YashanDb;
}

QString effectiveSchemaName(const ConnectionProfile &profile, const QString &schema) {
    const QString trimmed = schema.trimmed();
    if (!trimmed.isEmpty())
        return trimmed;
    if (isMySqlFamily(profile.driver) || isAnalyticalMySql(profile.driver))
        return profile.database;
    if (isSqliteFamily(profile.driver))
        return QStringLiteral("main");
    if (isPostgresFamily(profile.driver))
        return QStringLiteral("public");
    if (profile.driver == K::SQLServer)
        return QStringLiteral("dbo");
    return profile.database;
}

ConnectionProfile scopedProfileForSchema(const ConnectionProfile &profile, const QString &schema) {
    ConnectionProfile scoped = profile;
    if ((isMySqlFamily(scoped.driver) || isAnalyticalMySql(scoped.driver)) && !schema.trimmed().isEmpty())
        scoped.database = schema.trimmed();
    scoped.advanced.initialSql.clear();
    return scoped;
}

QString sqlStringLiteral(QString text, DatabaseKind driver) {
    if (isMySqlFamily(driver) || isAnalyticalMySql(driver))
        text.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
    text.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QStringLiteral("'") + text + QStringLiteral("'");
}

QString formatSqlLiteralValue(const QVariant &value, DatabaseKind driver) {
    if (!value.isValid() || value.isNull())
        return QStringLiteral("NULL");
    if (value.userType() == QMetaType::Bool) {
        if (isPostgresFamily(driver) || driver == K::DuckDb)
            return value.toBool() ? QStringLiteral("TRUE") : QStringLiteral("FALSE");
        return value.toBool() ? QStringLiteral("1") : QStringLiteral("0");
    }
    if (value.userType() == QMetaType::Int || value.userType() == QMetaType::LongLong ||
        value.userType() == QMetaType::UInt || value.userType() == QMetaType::ULongLong) {
        return QString::number(value.toLongLong());
    }
    if (value.userType() == QMetaType::Double)
        return QString::number(value.toDouble(), 'g', 17);
    if (value.userType() == QMetaType::QByteArray) {
        const QByteArray hex = value.toByteArray().toHex();
        if (isSqliteFamily(driver) || isMySqlFamily(driver))
            return QStringLiteral("X'%1'").arg(QString::fromLatin1(hex));
        if (isPostgresFamily(driver))
            return QStringLiteral("'\\x%1'").arg(QString::fromLatin1(hex));
        if (driver == K::SQLServer)
            return QStringLiteral("0x%1").arg(QString::fromLatin1(hex));
        return QStringLiteral("'%1'").arg(QString::fromLatin1(hex));
    }
    QString text;
    if (value.userType() == QMetaType::QDateTime)
        text = value.toDateTime().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
    else if (value.userType() == QMetaType::QDate)
        text = value.toDate().toString(QStringLiteral("yyyy-MM-dd"));
    else if (value.userType() == QMetaType::QTime)
        text = value.toTime().toString(QStringLiteral("HH:mm:ss"));
    else
        text = value.toString();
    return sqlStringLiteral(std::move(text), driver);
}

QVariant normalizeValueForTarget(const QVariant &value, const TableColumn &targetCol, DatabaseKind targetKind) {
    return transfer_detail::normalizeValueForTargetColumn(value, targetCol, targetKind);
}

bool supportsMultiRowInsert(DatabaseKind kind) {
    return isSqliteFamily(kind) || isMySqlFamily(kind) || isAnalyticalMySql(kind) || isPostgresFamily(kind) || kind == K::DuckDb;
}

bool supportsOnConflictUpsert(DatabaseKind kind) {
    return isSqliteFamily(kind) || isPostgresFamily(kind) || kind == K::DuckDb;
}

QString makeObjectKey(MigrationObjectKind kind, const QString &schema, const QString &name, const QString &detail) {
    QString key = migrationObjectKindKey(kind) + QLatin1Char(':') + schema + QLatin1Char(':') + name;
    const QString trimmedDetail = detail.trimmed();
    const QString upperDetail = trimmedDetail.toUpper();
    if (!trimmedDetail.isEmpty() && !upperDetail.startsWith(QStringLiteral("SQL_")) &&
        (kind == MigrationObjectKind::Function || kind == MigrationObjectKind::Procedure)) {
        key += QLatin1Char('(') + trimmedDetail.simplified() + QLatin1Char(')');
    }
    return key;
}

int objectKindOrderRank(MigrationObjectKind kind) {
    static constexpr MigrationObjectKind kOrder[] = {
        MigrationObjectKind::Sequence,
        MigrationObjectKind::Type,
        MigrationObjectKind::Table,
        MigrationObjectKind::TableData,
        MigrationObjectKind::Index,
        MigrationObjectKind::Constraint,
        MigrationObjectKind::ForeignKey,
        MigrationObjectKind::View,
        MigrationObjectKind::MaterializedView,
        MigrationObjectKind::Function,
        MigrationObjectKind::Procedure,
        MigrationObjectKind::Package,
        MigrationObjectKind::Trigger,
        MigrationObjectKind::DbLink,
    };
    for (int i = 0; i < int(sizeof(kOrder) / sizeof(kOrder[0])); ++i) {
        if (kOrder[i] == kind)
            return i;
    }
    return 14;
}

QString suggestedActionForError(MigrationErrorCategory category, const QString &rawError) {
    const QString lower = rawError.toLower();
    switch (category) {
    case MigrationErrorCategory::Syntax:
        return QStringLiteral("在结构编辑器或 AI 转换中检查目标方言保留字、引号及语法差异后重试");
    case MigrationErrorCategory::Permission:
        return QStringLiteral("核对目标库账号的 CREATE / INSERT / ALTER 权限并确认未处于只读模式");
    case MigrationErrorCategory::DataTypeIncompatible:
        return QStringLiteral("调整目标字段类型精度或长度映射（如改用 TEXT / CLOB / NUMERIC）后重试");
    case MigrationErrorCategory::MissingDependency:
        return QStringLiteral("先迁移或补建缺失的基表、序列、函数或外键依赖对象后再重试");
    case MigrationErrorCategory::UniqueOrPkConflict:
        return QStringLiteral("切换数据冲突策略为“覆盖(Truncate)”或“主键冲突更新(Upsert)”，或清理目标重复数据");
    case MigrationErrorCategory::Timeout:
        return QStringLiteral("降低并发/批次大小或配置限流参数，检查目标库锁等待后断点续传");
    case MigrationErrorCategory::Charset:
        return QStringLiteral("将目标库或字段字符集调整为 UTF8MB4 / UTF-8 后重试");
    case MigrationErrorCategory::Other:
        if (lower.contains(QStringLiteral("already exists")) || lower.contains(QStringLiteral("已存在")))
            return QStringLiteral("对象冲突策略设为“覆盖”或“跳过”后重试");
        return QStringLiteral("查看原始 SQL 与错误详情，手工修正目标 DDL 后单独测试执行");
    }
    return {};
}

void addUniqueNote(QStringList &notes, const QString &note) {
    if (!note.isEmpty() && !notes.contains(note))
        notes.append(note);
}

bool matchesAnyQualifier(const QString &value, const QStringList &qualifiers, Qt::CaseSensitivity cs) {
    const QString trimmed = value.trimmed();
    if (trimmed.isEmpty())
        return false;
    for (const QString &q : qualifiers) {
        if (!q.isEmpty() && trimmed.compare(q, cs) == 0)
            return true;
    }
    return false;
}

QStringList collectSourceQualifiers(const ConnectionProfile &source, const QStringList &sourceSchemas,
                                    const QString &extraSchema) {
    QStringList quals;
    auto addQual = [&](const QString &raw) {
        const QString t = raw.trimmed();
        if (!t.isEmpty() && !quals.contains(t))
            quals.append(t);
    };
    if (!isSqliteFamily(source.driver))
        addQual(source.database);
    for (const QString &s : sourceSchemas)
        addQual(effectiveSchemaName(source, s));
    if (!extraSchema.trimmed().isEmpty())
        addQual(effectiveSchemaName(source, extraSchema));
    return quals;
}


void escalateStatus(DdlConversionStatus &status, DdlConversionStatus next) {
    auto rank = [](DdlConversionStatus s) {
        switch (s) {
        case DdlConversionStatus::AutoSuccess: return 0;
        case DdlConversionStatus::Warning: return 1;
        case DdlConversionStatus::Degradable: return 2;
        case DdlConversionStatus::Skippable: return 3;
        case DdlConversionStatus::ManualRequired: return 4;
        case DdlConversionStatus::ManuallyEdited: return 5;
        }
        return 0;
    };
    if (rank(next) > rank(status))
        status = next;
}


qint64 queryTableRowCountSafe(Database &db, const ConnectionProfile &profile, const CatalogNode &node,
                              const QString &whereFilter, const Cancellation &cancel) {
    const QString qualified = tableQualifiedName(profile, node);
    QString sql = QStringLiteral("SELECT COUNT(*) FROM ") + qualified;
    if (!whereFilter.trimmed().isEmpty())
        sql += QStringLiteral(" WHERE ") + whereFilter.trimmed();
    const QueryResult res = db.execute(sql, {1, 4096, 1024}, cancel);
    if (res.cancelled || (cancel && cancel->load()))
        throw std::runtime_error("迁移已取消");
    if (!res.error.isEmpty())
        throw std::runtime_error(res.error.toStdString());
    if (res.rows.isEmpty() || res.rows.front().isEmpty())
        return 0;
    return res.rows.front().front().toLongLong();
}

bool targetObjectExists(Database &dstDb, const ConnectionProfile &scopedDst, MigrationObjectKind kind,
                        const QString &schema, const QString &name, const Cancellation &cancel,
                        bool caseSensitive) {
    const K k = scopedDst.driver;
    const Qt::CaseSensitivity cs = caseSensitive ? Qt::CaseSensitive : Qt::CaseInsensitive;
    const QString effSchema = effectiveSchemaName(scopedDst, schema);
    CatalogNode node;
    node.kind = migrationObjectKindKey(kind);
    node.object = node.name = name;
    if (isMySqlFamily(k) || isAnalyticalMySql(k))
        node.database = effSchema;
    else
        node.schema = effSchema;

    auto anyRowMatchesName = [&](const QueryResult &r) -> bool {
        if (!r.error.isEmpty() || r.rows.isEmpty())
            return false;
        for (const auto &row : r.rows) {
            if (row.value(0).toString().compare(name, cs) == 0)
                return true;
        }
        return false;
    };

    try {
        if (isSqliteFamily(k)) {
            if (kind == MigrationObjectKind::Table || kind == MigrationObjectKind::View ||
                kind == MigrationObjectKind::MaterializedView || kind == MigrationObjectKind::Trigger) {
                const QString type = (kind == MigrationObjectKind::Table)
                                         ? QStringLiteral("table")
                                         : (kind == MigrationObjectKind::Trigger ? QStringLiteral("trigger")
                                                                                 : QStringLiteral("view"));
                const QString nameCond = caseSensitive
                                             ? QStringLiteral("name=%1").arg(sqlStringLiteral(name, k))
                                             : QStringLiteral("LOWER(name)=LOWER(%1)").arg(sqlStringLiteral(name, k));
                const QString q = QStringLiteral("SELECT name FROM %1.sqlite_schema WHERE type=%2 AND %3")
                                      .arg(quoteIdentifier(effSchema, k), sqlStringLiteral(type, k), nameCond);
                const QueryResult r = dstDb.execute(q, {16, 4096, 256}, cancel);
                if (r.cancelled || (cancel && cancel->load()))
                    throw std::runtime_error("迁移已取消");
                if (r.error.isEmpty())
                    return anyRowMatchesName(r);
                const QString legacyQ = QStringLiteral("SELECT name FROM %1.sqlite_master WHERE type=%2 AND %3")
                                            .arg(quoteIdentifier(effSchema, k), sqlStringLiteral(type, k), nameCond);
                const QueryResult lr = dstDb.execute(legacyQ, {16, 4096, 256}, cancel);
                if (lr.cancelled || (cancel && cancel->load()))
                    throw std::runtime_error("迁移已取消");
                if (lr.error.isEmpty())
                    return anyRowMatchesName(lr);
            } else {
                return false;
            }
        }

        if (isMySqlFamily(k) || isAnalyticalMySql(k)) {
            QString q;
            const QString dbLit = sqlStringLiteral(effSchema, k);
            const QString nameLit = sqlStringLiteral(name, k);
            const auto schCond = [&](const QString &col) {
                return caseSensitive ? QStringLiteral("%1=%2").arg(col, dbLit)
                                     : QStringLiteral("LOWER(%1)=LOWER(%2)").arg(col, dbLit);
            };
            const auto objCond = [&](const QString &col) {
                return caseSensitive ? QStringLiteral("%1=%2").arg(col, nameLit)
                                     : QStringLiteral("LOWER(%1)=LOWER(%2)").arg(col, nameLit);
            };
            if (kind == MigrationObjectKind::Table) {
                q = QStringLiteral("SELECT TABLE_NAME FROM information_schema.TABLES WHERE %1 AND %2 AND TABLE_TYPE <> 'VIEW'")
                        .arg(schCond(QStringLiteral("TABLE_SCHEMA")), objCond(QStringLiteral("TABLE_NAME")));
            } else if (kind == MigrationObjectKind::View || kind == MigrationObjectKind::MaterializedView) {
                q = QStringLiteral("SELECT TABLE_NAME FROM information_schema.TABLES WHERE %1 AND %2 AND TABLE_TYPE = 'VIEW'")
                        .arg(schCond(QStringLiteral("TABLE_SCHEMA")), objCond(QStringLiteral("TABLE_NAME")));
            } else if (kind == MigrationObjectKind::Function || kind == MigrationObjectKind::Procedure) {
                q = QStringLiteral("SELECT ROUTINE_NAME FROM information_schema.ROUTINES WHERE %1 AND %2 AND ROUTINE_TYPE=%3")
                        .arg(schCond(QStringLiteral("ROUTINE_SCHEMA")),
                             objCond(QStringLiteral("ROUTINE_NAME")),
                             sqlStringLiteral(kind == MigrationObjectKind::Function ? QStringLiteral("FUNCTION") : QStringLiteral("PROCEDURE"), k));
            } else if (kind == MigrationObjectKind::Trigger) {
                q = QStringLiteral("SELECT TRIGGER_NAME FROM information_schema.TRIGGERS WHERE %1 AND %2")
                        .arg(schCond(QStringLiteral("TRIGGER_SCHEMA")), objCond(QStringLiteral("TRIGGER_NAME")));
            } else if (kind == MigrationObjectKind::Sequence) {
                q = QStringLiteral("SELECT TABLE_NAME FROM information_schema.TABLES WHERE %1 AND %2 AND TABLE_TYPE='SEQUENCE'")
                        .arg(schCond(QStringLiteral("TABLE_SCHEMA")), objCond(QStringLiteral("TABLE_NAME")));
            }
            if (!q.isEmpty()) {
                const QueryResult r = dstDb.execute(q, {16, 4096, 256}, cancel);
                if (r.cancelled || (cancel && cancel->load()))
                    throw std::runtime_error("迁移已取消");
                if (r.error.isEmpty())
                    return anyRowMatchesName(r);
            }
            if (kind != MigrationObjectKind::Table && kind != MigrationObjectKind::View &&
                kind != MigrationObjectKind::MaterializedView) {
                return false;
            }
        }

        if (isPostgresFamily(k)) {
            const QString schLit = sqlStringLiteral(effSchema, k);
            const QString nameLit = sqlStringLiteral(name, k);
            const QString nspCond = caseSensitive ? QStringLiteral("n.nspname=%1").arg(schLit)
                                                  : QStringLiteral("LOWER(n.nspname)=LOWER(%1)").arg(schLit);
            const auto objCond = [&](const QString &col) {
                return caseSensitive ? QStringLiteral("%1=%2").arg(col, nameLit)
                                     : QStringLiteral("LOWER(%1)=LOWER(%2)").arg(col, nameLit);
            };
            QString q;
            if (kind == MigrationObjectKind::Table) {
                q = QStringLiteral("SELECT c.relname FROM pg_catalog.pg_class c JOIN pg_catalog.pg_namespace n ON n.oid=c.relnamespace WHERE %1 AND %2 AND c.relkind IN ('r','p','f')")
                        .arg(nspCond, objCond(QStringLiteral("c.relname")));
            } else if (kind == MigrationObjectKind::View) {
                q = QStringLiteral("SELECT c.relname FROM pg_catalog.pg_class c JOIN pg_catalog.pg_namespace n ON n.oid=c.relnamespace WHERE %1 AND %2 AND c.relkind='v'")
                        .arg(nspCond, objCond(QStringLiteral("c.relname")));
            } else if (kind == MigrationObjectKind::MaterializedView) {
                q = QStringLiteral("SELECT c.relname FROM pg_catalog.pg_class c JOIN pg_catalog.pg_namespace n ON n.oid=c.relnamespace WHERE %1 AND %2 AND c.relkind='m'")
                        .arg(nspCond, objCond(QStringLiteral("c.relname")));
            } else if (kind == MigrationObjectKind::Sequence) {
                q = QStringLiteral("SELECT c.relname FROM pg_catalog.pg_class c JOIN pg_catalog.pg_namespace n ON n.oid=c.relnamespace WHERE %1 AND %2 AND c.relkind='S'")
                        .arg(nspCond, objCond(QStringLiteral("c.relname")));
            } else if (kind == MigrationObjectKind::Type) {
                q = QStringLiteral("SELECT t.typname FROM pg_catalog.pg_type t JOIN pg_catalog.pg_namespace n ON n.oid=t.typnamespace LEFT JOIN pg_catalog.pg_class c ON c.oid=t.typrelid WHERE %1 AND %2 AND (t.typtype IN ('d','e','r','m') OR (t.typtype='c' AND c.relkind='c'))")
                        .arg(nspCond, objCond(QStringLiteral("t.typname")));
            } else if (kind == MigrationObjectKind::Function || kind == MigrationObjectKind::Procedure) {
                q = QStringLiteral("SELECT p.proname FROM pg_catalog.pg_proc p JOIN pg_catalog.pg_namespace n ON n.oid=p.pronamespace WHERE %1 AND %2")
                        .arg(nspCond, objCond(QStringLiteral("p.proname")));
            } else if (kind == MigrationObjectKind::Trigger) {
                q = QStringLiteral("SELECT t.tgname FROM pg_catalog.pg_trigger t JOIN pg_catalog.pg_class c ON c.oid=t.tgrelid JOIN pg_catalog.pg_namespace n ON n.oid=c.relnamespace WHERE NOT t.tgisinternal AND %1 AND %2")
                        .arg(nspCond, objCond(QStringLiteral("t.tgname")));
            }
            if (!q.isEmpty()) {
                const QueryResult r = dstDb.execute(q, {16, 4096, 256}, cancel);
                if (r.cancelled || (cancel && cancel->load()))
                    throw std::runtime_error("迁移已取消");
                if (r.error.isEmpty())
                    return anyRowMatchesName(r);
            }
            if (kind != MigrationObjectKind::Table && kind != MigrationObjectKind::View &&
                kind != MigrationObjectKind::MaterializedView) {
                return false;
            }
        }

        if (isOracleFamily(k) || k == K::Dameng) {
            const QString ownerLit = sqlStringLiteral(caseSensitive ? effSchema : effSchema.toUpper(), k);
            const QString objLit = sqlStringLiteral(caseSensitive ? name : name.toUpper(), k);
            const QString q = caseSensitive
                                  ? QStringLiteral("SELECT object_name FROM all_objects WHERE owner=%1 AND object_name=%2")
                                        .arg(ownerLit, objLit)
                                  : QStringLiteral("SELECT object_name FROM all_objects WHERE UPPER(owner)=UPPER(%1) AND UPPER(object_name)=UPPER(%2)")
                                        .arg(ownerLit, objLit);
            const QueryResult r = dstDb.execute(q, {16, 4096, 256}, cancel);
            if (r.cancelled || (cancel && cancel->load()))
                throw std::runtime_error("迁移已取消");
            if (r.error.isEmpty())
                return anyRowMatchesName(r);
            if (kind != MigrationObjectKind::Table && kind != MigrationObjectKind::View &&
                kind != MigrationObjectKind::MaterializedView) {
                return false;
            }
        }

        if (k == K::SQLServer) {
            const QString schLit = sqlStringLiteral(effSchema, k);
            const QString nameLit = sqlStringLiteral(name, k);
            const QString q = caseSensitive
                                  ? QStringLiteral("SELECT o.name FROM sys.objects o JOIN sys.schemas s ON s.schema_id=o.schema_id WHERE s.name=%1 AND o.name=%2")
                                        .arg(schLit, nameLit)
                                  : QStringLiteral("SELECT o.name FROM sys.objects o JOIN sys.schemas s ON s.schema_id=o.schema_id WHERE LOWER(s.name)=LOWER(%1) AND LOWER(o.name)=LOWER(%2)")
                                        .arg(schLit, nameLit);
            const QueryResult r = dstDb.execute(q, {16, 4096, 256}, cancel);
            if (r.cancelled || (cancel && cancel->load()))
                throw std::runtime_error("迁移已取消");
            if (r.error.isEmpty())
                return anyRowMatchesName(r);
            if (kind != MigrationObjectKind::Table && kind != MigrationObjectKind::View &&
                kind != MigrationObjectKind::MaterializedView) {
                return false;
            }
        }

        if (kind == MigrationObjectKind::Table || kind == MigrationObjectKind::View ||
            kind == MigrationObjectKind::MaterializedView) {
            const QString q = QStringLiteral("SELECT 1 FROM ") + tableQualifiedName(scopedDst, node) +
                              QStringLiteral(" WHERE 1=0");
            const QueryResult r = dstDb.execute(q, {1, 4096, 256}, cancel);
            if (r.cancelled || (cancel && cancel->load()))
                throw std::runtime_error("迁移已取消");
            return r.error.isEmpty();
        }
    } catch (const std::exception &) {
        if (cancel && cancel->load())
            throw;
    }
    return false;
}


QString formatDbTypeAndVersion(DatabaseKind kind, const QString &version) {
    const QString name = kind == DatabaseKind::Unknown ? QStringLiteral("未知数据库") : databaseKindName(kind);
    const QString ver = version.trimmed();
    return ver.isEmpty() ? quesail::trText(QStringLiteral("%1（版本未提供）")).arg(name)
                         : QStringLiteral("%1 %2").arg(name, ver);
}

bool isEngineReservedConstraintName(DatabaseKind kind, const QString &name) {
    return isSystemGeneratedConstraintName(kind, name);
}

QString formatAddPrimaryKeySql(DatabaseKind kind, const QString &qualTable, const QString &rawPkName,
                               bool pkSystemGenerated, const QString &tableObjectName, const QStringList &pkCols) {
    if (pkSystemGenerated || isSystemGeneratedConstraintName(kind, rawPkName)) {
        return QStringLiteral("ALTER TABLE %1 ADD PRIMARY KEY (%2)")
            .arg(qualTable, formatIdentifierList(pkCols, kind));
    }
    const QString pkName = !rawPkName.trimmed().isEmpty()
                               ? rawPkName.trimmed()
                               : QStringLiteral("pk_%1").arg(tableObjectName);
    return QStringLiteral("ALTER TABLE %1 ADD CONSTRAINT %2 PRIMARY KEY (%3)")
        .arg(qualTable, quoteIdentifier(pkName, kind), formatIdentifierList(pkCols, kind));
}

QString formatSplitConstraintFallbackSql(const ConnectionProfile &target, const TableDefinition &def,
                                         const TableObject &obj) {
    const K k = target.driver;
    const QString qualTable = tableQualifiedName(target, def.node);
    const bool omitName = obj.systemGenerated || obj.name.trimmed().isEmpty() ||
                          isSystemGeneratedConstraintName(k, obj.name);
    const QString constraintClause = omitName
                                         ? QString{}
                                         : (QStringLiteral("CONSTRAINT ") +
                                            quoteIdentifier(obj.name.trimmed(), k) + QLatin1Char(' '));
    if (obj.kind == TableObjectKind::Check) {
        if (obj.expression.trimmed().isEmpty())
            return {};
        return QStringLiteral("ALTER TABLE %1 ADD %2CHECK (%3)")
            .arg(qualTable, constraintClause, obj.expression.trimmed());
    }
    if (obj.kind == TableObjectKind::Index && obj.constraint) {
        const QString cols = !obj.expression.trimmed().isEmpty()
                                 ? obj.expression.trimmed()
                                 : formatIdentifierList(obj.columns, k);
        if (cols.isEmpty())
            return {};
        return QStringLiteral("ALTER TABLE %1 ADD %2UNIQUE (%3)")
            .arg(qualTable, constraintClause, cols);
    }
    if (obj.kind == TableObjectKind::ForeignKey) {
        if (obj.columns.isEmpty() || obj.referenceTable.isEmpty() || obj.referenceColumns.isEmpty())
            return {};
        CatalogNode refNode;
        refNode.kind = QStringLiteral("table");
        refNode.object = refNode.name = obj.referenceTable;
        if (isMySqlFamily(k)) {
            refNode.database = obj.referenceSchema.isEmpty()
                                   ? (obj.referenceDatabase.isEmpty() ? def.node.database : obj.referenceDatabase)
                                   : obj.referenceSchema;
        } else if (!isSqliteFamily(k)) {
            refNode.schema = obj.referenceSchema.isEmpty() ? def.node.schema : obj.referenceSchema;
        }
        QString sql = QStringLiteral("ALTER TABLE %1 ADD %2FOREIGN KEY (%3) REFERENCES %4 (%5)")
                          .arg(qualTable, constraintClause,
                               formatIdentifierList(obj.columns, k),
                               tableQualifiedName(target, refNode),
                               formatIdentifierList(obj.referenceColumns, k));
        const QString del = obj.onDelete.trimmed().toUpper();
        const QString upd = obj.onUpdate.trimmed().toUpper();
        if (!del.isEmpty() && del != QLatin1String("NO ACTION"))
            sql += QStringLiteral(" ON DELETE ") + del;
        if (!upd.isEmpty() && upd != QLatin1String("NO ACTION") && !isOracleFamily(k))
            sql += QStringLiteral(" ON UPDATE ") + upd;
        return sql;
    }
    return {};
}

QString qualifyUnqualifiedCreateObjectHeader(const QString &ddl, MigrationObjectKind kind,
                                             const QString &targetSchema, DatabaseKind targetKind) {
    const QString trimmedSchema = targetSchema.trimmed();
    if (ddl.trimmed().isEmpty() || trimmedSchema.isEmpty() || isSqliteFamily(targetKind))
        return ddl;

    static constexpr struct { MigrationObjectKind kind; const char *pattern; } kKindPatterns[] = {
        {MigrationObjectKind::View, "VIEW"},
        {MigrationObjectKind::MaterializedView, "MATERIALIZED\\s+VIEW"},
        {MigrationObjectKind::Trigger, "TRIGGER"},
        {MigrationObjectKind::Function, "FUNCTION"},
        {MigrationObjectKind::Procedure, "PROCEDURE"},
        {MigrationObjectKind::Package, "PACKAGE(?:\\s+BODY)?"},
        {MigrationObjectKind::Sequence, "SEQUENCE"},
        {MigrationObjectKind::Type, "TYPE(?:\\s+BODY)?"},
    };
    QString kindPattern;
    for (int i = 0; i < int(sizeof(kKindPatterns) / sizeof(kKindPatterns[0])); ++i) {
        if (kKindPatterns[i].kind == kind) {
            kindPattern = QString::fromLatin1(kKindPatterns[i].pattern);
            break;
        }
    }
    if (kindPattern.isEmpty())
        return ddl;

    // Skip leading whitespace and SQL comments (-- line, /* block */) to reach the first keyword.
    const int n = ddl.size();
    int stmtStart = 0;
    while (stmtStart < n) {
        while (stmtStart < n && ddl.at(stmtStart).isSpace())
            ++stmtStart;
        if (stmtStart + 1 < n && ddl.at(stmtStart) == QLatin1Char('-') &&
            ddl.at(stmtStart + 1) == QLatin1Char('-')) {
            const int nl = ddl.indexOf(QLatin1Char('\n'), stmtStart + 2);
            stmtStart = (nl < 0) ? n : (nl + 1);
            continue;
        }
        if (stmtStart + 1 < n && ddl.at(stmtStart) == QLatin1Char('/') &&
            ddl.at(stmtStart + 1) == QLatin1Char('*')) {
            const int close = ddl.indexOf(QLatin1String("*/"), stmtStart + 2);
            if (close < 0)
                return ddl;
            stmtStart = close + 2;
            continue;
        }
        break;
    }
    if (stmtStart >= n)
        return ddl;

    const QRegularExpression hdrRx(
        QStringLiteral("CREATE\\s+(?:OR\\s+(?:REPLACE|ALTER)\\s+)?(?:(?:NO\\s+)?FORCE\\s+)?"
                       "(?:(?:NON)?EDITIONABLE\\s+)?(?:(?:GLOBAL\\s+|LOCAL\\s+)?TEMP(?:ORARY)?\\s+)?") +
            kindPattern + QStringLiteral("\\s+(?:IF\\s+NOT\\s+EXISTS\\s+)?"),
        QRegularExpression::CaseInsensitiveOption);
    const auto m = hdrRx.match(ddl, stmtStart, QRegularExpression::NormalMatch,
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
                               QRegularExpression::AnchorAtOffsetMatchOption);
#else
                               QRegularExpression::AnchoredMatchOption); // qt5-compat-allow: Qt 5.15 fallback
#endif
    if (!m.hasMatch())
        return ddl;

    const int nameStart = static_cast<int>(m.capturedEnd());
    int nameEnd = nameStart;
    SqlIdentToken tok;
    if (!parseSqlIdentAt(ddl, nameStart, nameEnd, tok))
        return ddl;

    int after = nameEnd;
    while (after < n && ddl.at(after).isSpace())
        ++after;
    if (after < n && ddl.at(after) == QLatin1Char('.'))
        return ddl;

    QString out = ddl;
    out.insert(nameStart, quoteIdentifier(trimmedSchema, targetKind) + QLatin1Char('.'));
    return out;
}

} // namespace migration_detail

using namespace quesail::migration_detail;

QString migrationErrorCategoryLabel(MigrationErrorCategory category) {
    switch (category) {
    case MigrationErrorCategory::Syntax: return quesail::trText(QStringLiteral("语法错误"));
    case MigrationErrorCategory::Permission: return quesail::trText(QStringLiteral("权限不足"));
    case MigrationErrorCategory::DataTypeIncompatible: return quesail::trText(QStringLiteral("数据类型不兼容"));
    case MigrationErrorCategory::MissingDependency: return quesail::trText(QStringLiteral("缺少依赖对象"));
    case MigrationErrorCategory::UniqueOrPkConflict: return quesail::trText(QStringLiteral("主键/唯一约束冲突"));
    case MigrationErrorCategory::Timeout: return quesail::trText(QStringLiteral("超时或锁等待"));
    case MigrationErrorCategory::Charset: return quesail::trText(QStringLiteral("字符集或编码冲突"));
    case MigrationErrorCategory::Other: break;
    }
    return quesail::trText(QStringLiteral("其他错误"));
}

QString migrationPhaseLabel(MigrationPhase phase) {
    switch (phase) {
    case MigrationPhase::SchemaCreate: return quesail::trText(QStringLiteral("结构创建"));
    case MigrationPhase::DataInsert: return quesail::trText(QStringLiteral("数据写入"));
    case MigrationPhase::RoutineCompile: return quesail::trText(QStringLiteral("例程编译"));
    case MigrationPhase::ConstraintAdd: return quesail::trText(QStringLiteral("约束添加"));
    case MigrationPhase::IndexCreate: return quesail::trText(QStringLiteral("索引创建"));
    case MigrationPhase::Verification: return quesail::trText(QStringLiteral("结果校验"));
    }
    return quesail::trText(QStringLiteral("结构创建"));
}


QString ddlConversionStatusLabel(DdlConversionStatus status) {
    switch (status) {
    case DdlConversionStatus::AutoSuccess: return quesail::trText(QStringLiteral("等价转换"));
    case DdlConversionStatus::Warning: return quesail::trText(QStringLiteral("兼容转换"));
    case DdlConversionStatus::Degradable: return quesail::trText(QStringLiteral("可降级"));
    case DdlConversionStatus::Skippable: return quesail::trText(QStringLiteral("可跳过"));
    case DdlConversionStatus::ManualRequired: return quesail::trText(QStringLiteral("必须人工处理"));
    case DdlConversionStatus::ManuallyEdited: return quesail::trText(QStringLiteral("已人工编辑"));
    }
    return quesail::trText(QStringLiteral("等价转换"));
}


QString extractMigrationErrorCode(const QString &rawError) {
    if (rawError.trimmed().isEmpty())
        return {};

    static const QRegularExpression oraRx(QStringLiteral("\\b((?:ORA|PLS|DM)-\\d{4,5})\\b"),
                                          QRegularExpression::CaseInsensitiveOption);
    if (const auto m = oraRx.match(rawError); m.hasMatch())
        return m.captured(1).toUpper();

    static const QRegularExpression sqliteRx(
        QStringLiteral("\\b(SQLITE_(?:ERROR|CONSTRAINT|BUSY|LOCKED|READONLY|PERM|AUTH|MISMATCH|TOOBIG|RANGE|CORRUPT|NOMEM|IOERR)(?:_[A-Z0-9]+)?)\\b"),
        QRegularExpression::CaseInsensitiveOption);
    if (const auto m = sqliteRx.match(rawError); m.hasMatch())
        return m.captured(1).toUpper();

    static const QRegularExpression sqlStateRx(
        QStringLiteral("\\bSQLSTATE\\s*[:=\\[]?\\s*([0-9A-Z]{5})\\b"),
        QRegularExpression::CaseInsensitiveOption);
    if (const auto m = sqlStateRx.match(rawError); m.hasMatch())
        return m.captured(1).toUpper();

    static const QRegularExpression mysqlRx(
        QStringLiteral("\\b(?:ERROR|Errno|MySQL\\s+error)\\s*[:#]?\\s*(\\d{4,5})\\b"),
        QRegularExpression::CaseInsensitiveOption);
    if (const auto m = mysqlRx.match(rawError); m.hasMatch())
        return m.captured(1);

    static const QRegularExpression mssqlRx(
        QStringLiteral("\\b(?:Msg|Message)\\s+(\\d{1,6})\\b"),
        QRegularExpression::CaseInsensitiveOption);
    if (const auto m = mssqlRx.match(rawError); m.hasMatch())
        return m.captured(1);

    static const QRegularExpression dmBracketRx(QStringLiteral("\\[(-\\d{4,5})\\]"));
    if (const auto m = dmBracketRx.match(rawError); m.hasMatch())
        return m.captured(1);

    static const QRegularExpression dmLabeledRx(
        QStringLiteral("(?:DM|错误码|error\\s*code)\\s*[:=\\[]?\\s*(-\\d{4,5})"),
        QRegularExpression::CaseInsensitiveOption);
    if (const auto m = dmLabeledRx.match(rawError); m.hasMatch())
        return m.captured(1);

    static const QRegularExpression codeParenRx(QStringLiteral("\\(code\\s+(\\d+)\\)"),
                                                QRegularExpression::CaseInsensitiveOption);
    if (const auto m = codeParenRx.match(rawError); m.hasMatch())
        return m.captured(1);

    return {};
}

MigrationErrorCategory classifyMigrationError(const QString &rawError) {
    const QString code = extractMigrationErrorCode(rawError);
    const QString lower = rawError.toLower();

    // Unique / Primary Key Conflict
    if (code == QLatin1String("23505") || code == QLatin1String("ORA-00001") ||
        code == QLatin1String("-6602") || code == QLatin1String("-6603") ||
        code == QLatin1String("1062") || code == QLatin1String("1586") ||
        code == QLatin1String("2627") || code == QLatin1String("2601") ||
        code.startsWith(QLatin1String("SQLITE_CONSTRAINT_UNIQUE")) ||
        code.startsWith(QLatin1String("SQLITE_CONSTRAINT_PRIMARYKEY")) ||
        lower.contains(QStringLiteral("duplicate entry")) ||
        lower.contains(QStringLiteral("duplicate key")) ||
        lower.contains(QStringLiteral("duplicate foreign key constraint name")) ||
        lower.contains(QStringLiteral("unique constraint")) ||
        lower.contains(QStringLiteral("violates unique")) ||
        lower.contains(QStringLiteral("primary key constraint")) ||
        (lower.contains(QStringLiteral("unique")) && lower.contains(QStringLiteral("failed")))) {
        return MigrationErrorCategory::UniqueOrPkConflict;
    }

    // Timeout / Lock wait
    if (code == QLatin1String("57014") || code == QLatin1String("55P03") || code == QLatin1String("40P01") ||
        code == QLatin1String("-6407") || code == QLatin1String("-6408") || code == QLatin1String("-6102") ||
        code == QLatin1String("1205") || code == QLatin1String("1213") ||
        code == QLatin1String("ORA-01013") || code == QLatin1String("ORA-00054") || code == QLatin1String("ORA-00060") ||
        code == QLatin1String("SQLITE_BUSY") || code == QLatin1String("SQLITE_LOCKED") || code == QLatin1String("1222") ||
        lower.contains(QStringLiteral("timeout")) || lower.contains(QStringLiteral("timed out")) ||
        lower.contains(QStringLiteral("lock wait")) || lower.contains(QStringLiteral("deadlock")) ||
        lower.contains(QStringLiteral("database is locked")) ||
        lower.contains(QStringLiteral("canceling statement")) ||
        lower.contains(QStringLiteral("超时")) || lower.contains(QStringLiteral("锁等待"))) {
        return MigrationErrorCategory::Timeout;
    }

    // Permission
    if (code == QLatin1String("42501") || code == QLatin1String("1044") || code == QLatin1String("1045") ||
        code == QLatin1String("-5504") || code == QLatin1String("-5510") ||
        code == QLatin1String("1142") || code == QLatin1String("1143") || code == QLatin1String("1227") ||
        code == QLatin1String("ORA-01031") || code == QLatin1String("ORA-01950") ||
        code == QLatin1String("229") || code == QLatin1String("230") || code == QLatin1String("262") ||
        code == QLatin1String("SQLITE_PERM") || code == QLatin1String("SQLITE_AUTH") || code == QLatin1String("SQLITE_READONLY") ||
        lower.contains(QStringLiteral("permission denied")) ||
        lower.contains(QStringLiteral("access denied")) ||
        lower.contains(QStringLiteral("insufficient privileges")) ||
        lower.contains(QStringLiteral("not authorized")) ||
        lower.contains(QStringLiteral("read-only")) ||
        lower.contains(QStringLiteral("readonly")) ||
        lower.contains(QStringLiteral("权限")) || lower.contains(QStringLiteral("只读"))) {
        return MigrationErrorCategory::Permission;
    }

    // Missing Dependency
    if (code == QLatin1String("42P01") || code == QLatin1String("42704") || code == QLatin1String("42883") ||
        code == QLatin1String("-2103") || code == QLatin1String("-2106") || code == QLatin1String("-2107") ||
        code == QLatin1String("-2108") || code == QLatin1String("-2111") || code == QLatin1String("-2116") ||
        code == QLatin1String("-6606") || code == QLatin1String("-6607") ||
        code == QLatin1String("3F000") || code == QLatin1String("1146") || code == QLatin1String("1305") ||
        code == QLatin1String("ORA-00942") || code == QLatin1String("ORA-02289") || code == QLatin1String("ORA-04043") ||
        code == QLatin1String("208") || code == QLatin1String("2812") || code == QLatin1String("3701") ||
        lower.contains(QStringLiteral("does not exist")) || lower.contains(QStringLiteral("doesn't exist")) ||
        lower.contains(QStringLiteral("no such table")) || lower.contains(QStringLiteral("no such view")) ||
        lower.contains(QStringLiteral("no such function")) || lower.contains(QStringLiteral("unknown table")) ||
        lower.contains(QStringLiteral("unknown database")) || lower.contains(QStringLiteral("unknown schema")) ||
        lower.contains(QStringLiteral("table or view does not exist")) ||
        lower.contains(QStringLiteral("undefined table")) || lower.contains(QStringLiteral("invalid object name")) ||
        lower.contains(QStringLiteral("foreign key constraint")) || lower.contains(QStringLiteral("referenced table")) ||
        lower.contains(QStringLiteral("无效的表或视图名")) || lower.contains(QStringLiteral("无效的列名")) ||
        lower.contains(QStringLiteral("无效的模式名")) ||
        lower.contains(QStringLiteral("invalid table or view name")) ||
        lower.contains(QStringLiteral("invalid column name")) ||
        lower.contains(QStringLiteral("invalid schema name")) ||
        lower.contains(QStringLiteral("不存在"))) {
        return MigrationErrorCategory::MissingDependency;
    }

    // Charset / Encoding
    if (code == QLatin1String("22021") || code == QLatin1String("22P05") || code == QLatin1String("1366") ||
        code == QLatin1String("1267") || code == QLatin1String("1273") || code == QLatin1String("1115") ||
        code == QLatin1String("ORA-01401") || code == QLatin1String("ORA-12899") || code == QLatin1String("ORA-29275") ||
        code == QLatin1String("-6169") || code == QLatin1String("-6170") ||
        code == QLatin1String("3850") ||
        lower.contains(QStringLiteral("charset")) || lower.contains(QStringLiteral("character set")) ||
        lower.contains(QStringLiteral("incorrect string value")) ||
        lower.contains(QStringLiteral("invalid byte sequence")) ||
        lower.contains(QStringLiteral("untranslatable character")) ||
        lower.contains(QStringLiteral("illegal mix of collations")) ||
        lower.contains(QStringLiteral("unknown collation")) ||
        lower.contains(QStringLiteral("字符集")) || lower.contains(QStringLiteral("编码"))) {
        return MigrationErrorCategory::Charset;
    }

    // DataType Incompatible / Truncation
    if (code == QLatin1String("42804") || code == QLatin1String("22P02") || code == QLatin1String("22001") ||
        code == QLatin1String("22003") || code == QLatin1String("22007") || code == QLatin1String("22008") ||
        code == QLatin1String("42703") || code == QLatin1String("1067") || code == QLatin1String("1264") || code == QLatin1String("1265") ||
        code == QLatin1String("-6108") || code == QLatin1String("-6111") ||
        code == QLatin1String("-6116") || code == QLatin1String("-6120") ||
        code == QLatin1String("1292") || code == QLatin1String("1406") ||
        code == QLatin1String("ORA-01438") || code == QLatin1String("ORA-01722") ||
        code == QLatin1String("ORA-01843") || code == QLatin1String("ORA-01861") || code == QLatin1String("ORA-00902") ||
        code == QLatin1String("8115") || code == QLatin1String("8152") || code == QLatin1String("245") ||
        code == QLatin1String("241") || code == QLatin1String("SQLITE_MISMATCH") ||
        lower.contains(QStringLiteral("data too long")) || lower.contains(QStringLiteral("value too long")) ||
        lower.contains(QStringLiteral("out of range")) || lower.contains(QStringLiteral("datatype mismatch")) ||
        lower.contains(QStringLiteral("type mismatch")) || lower.contains(QStringLiteral("invalid input syntax")) ||
        lower.contains(QStringLiteral("cannot cast")) || lower.contains(QStringLiteral("cannot be cast")) ||
        lower.contains(QStringLiteral("incompatible")) || lower.contains(QStringLiteral("conversion failed")) ||
        lower.contains(QStringLiteral("invalid data type")) || lower.contains(QStringLiteral("unknown data type")) ||
        lower.contains(QStringLiteral("invalid default value")) || lower.contains(QStringLiteral("invalid default")) ||
        lower.contains(QStringLiteral("类型不兼容"))) {
        return MigrationErrorCategory::DataTypeIncompatible;
    }

    // Syntax
    if (code == QLatin1String("42601") || code == QLatin1String("1064") ||
        code == QLatin1String("1068") || code == QLatin1String("1075") ||
        code == QLatin1String("-2007") || code == QLatin1String("-2124") ||
        code == QLatin1String("-2128") || code == QLatin1String("-2206") ||
        code == QLatin1String("ORA-00900") || code == QLatin1String("ORA-00904") ||
        code == QLatin1String("ORA-00905") || code == QLatin1String("ORA-00907") ||
        code == QLatin1String("ORA-00933") || code == QLatin1String("ORA-00936") ||
        code == QLatin1String("102") || code == QLatin1String("156") ||
        lower.contains(QStringLiteral("syntax error")) || lower.contains(QStringLiteral("parse error")) ||
        lower.contains(QStringLiteral("error in your sql syntax")) ||
        lower.contains(QStringLiteral("near \"")) || lower.contains(QStringLiteral("unexpected token")) ||
        lower.contains(QStringLiteral("missing keyword")) ||
        lower.contains(QStringLiteral("command not properly ended")) ||
        lower.contains(QStringLiteral("unrecognized token")) || lower.contains(QStringLiteral("语法错误")) ||
        lower.contains(QStringLiteral("语法分析出错")) ||
        lower.contains(QStringLiteral("incorrect table definition")) ||
        lower.contains(QStringLiteral("must be defined as a key")) ||
        lower.contains(QStringLiteral("multiple primary key")) ||
        lower.contains(QStringLiteral("无效的约束名")) ||
        lower.contains(QStringLiteral("invalid constraint name")) ||
        lower.contains(QStringLiteral("无法解析的成员访问表达式")) ||
        lower.contains(QStringLiteral("default约束表达式无效"))) {
        return MigrationErrorCategory::Syntax;
    }

    return MigrationErrorCategory::Other;
}


MigrationTaskPlan planMigrationTask(const ConnectionProfile &source, const QStringList &sourceSchemas,
                                    const ConnectionProfile &target, const QString &targetSchema,
                                    ObjectSelectionMode selectionMode,
                                    ObjectConflictPolicy objectConflict,
                                    DataConflictPolicy dataConflict,
                                    const Cancellation &cancel) {
    MigrationTaskPlan plan;
    plan.taskId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    plan.sourceProfileId = source.id;
    plan.targetProfileId = target.id;
    plan.sourceDatabase = source.database;
    plan.targetDatabase = target.database;
    plan.sourceSchemas = sourceSchemas;
    if (plan.sourceSchemas.isEmpty())
        plan.sourceSchemas.append(effectiveSchemaName(source, {}));
    plan.targetSchema = effectiveSchemaName(target, targetSchema);
    plan.selectionMode = selectionMode;
    plan.objectConflict = objectConflict;
    plan.dataConflict = dataConflict;

    if (cancel && cancel->load()) {
        plan.cancelled = true;
        return plan;
    }

    QVector<MigrationObjectPlan> allObjects;
    QSet<QString> seenKeys;

    for (const QString &rawSchema : plan.sourceSchemas) {
        if (cancel && cancel->load()) {
            plan.cancelled = true;
            return plan;
        }
        const QString effSrcSchema = effectiveSchemaName(source, rawSchema);
        const ConnectionProfile scopedSrc = scopedProfileForSchema(source, effSrcSchema);
        auto srcDb = connectDatabase(scopedSrc);

        // 1. Discover and plan tables via planDataTransfer (includes FK topological sorting).
        DataTransferPlan dtPlan = planDataTransfer(
            source, effSrcSchema, target, plan.targetSchema, {},
            DataTransferMode::SchemaAndData, DataTransferConflict::Fail, cancel);
        if (dtPlan.cancelled || (cancel && cancel->load())) {
            plan.cancelled = true;
            return plan;
        }
        plan.warnings += dtPlan.warnings;

        // Read catalog table stats for size estimates.
        QHash<QString, qint64> tableBytesMap;
        QHash<QString, qint64> tableRowsMap;
        {
            CatalogNode tblFolder;
            tblFolder.kind = QStringLiteral("tables");
            tblFolder.database = scopedSrc.database;
            tblFolder.schema = effSrcSchema;
            try {
                const CatalogResult tblCat = loadCatalog(*srcDb, scopedSrc, tblFolder, cancel);
                for (const auto &n : tblCat.nodes) {
                    const qint64 bytes = n.tableProperties.value(QStringLiteral("dataLength"),
                                                               n.tableProperties.value(QStringLiteral("bytes"), 0))
                                             .toLongLong();
                    const qint64 rows = n.tableProperties.value(QStringLiteral("rows"),
                                                              n.tableProperties.value(QStringLiteral("rowCount"), 0))
                                            .toLongLong();
                    tableBytesMap.insert(n.object.toCaseFolded(), bytes);
                    tableRowsMap.insert(n.object.toCaseFolded(), rows);
                }
            } catch (const std::exception &) {
                if (cancel && cancel->load()) {
                    plan.cancelled = true;
                    return plan;
                }
            }
        }

        const ConnectionProfile scopedDst = scopedProfileForSchema(target, plan.targetSchema);
        QHash<QString, TableDefinition> prefetchedSrcTables;
        if (!isSqliteFamily(source.driver) && int(dtPlan.tables.size()) >= 2) {
            QVector<CatalogNode> srcNodes;
            srcNodes.reserve(int(dtPlan.tables.size()));
            for (const auto &tp : dtPlan.tables)
                srcNodes.push_back(tp.sourceTable);
            prefetchedSrcTables = er::prefetchTableDefinitionsByName(*srcDb, scopedSrc, effSrcSchema, srcNodes, cancel);
        }

        QHash<QString, QSet<QString>> seenIdxNamesBySchema;
        for (const auto &tpSeed : dtPlan.tables) {
            const QString seedName = (objectConflict == ObjectConflictPolicy::Rename)
                                         ? (tpSeed.sourceTable.object + QStringLiteral("_migrated"))
                                         : tpSeed.sourceTable.object;
            migration_qrw::seedSchemaIndexNamespace(plan.targetSchema, seedName, seenIdxNamesBySchema);
        }

        for (auto &tp : dtPlan.tables) {
            if (cancel && cancel->load()) {
                plan.cancelled = true;
                return plan;
            }
            MigrationObjectPlan obj;
            obj.kind = MigrationObjectKind::Table;
            obj.schema = effSrcSchema;
            obj.name = tp.sourceTable.object;
            obj.targetName = (objectConflict == ObjectConflictPolicy::Rename)
                                 ? (obj.name + QStringLiteral("_migrated"))
                                 : obj.name;
            obj.objectKey = makeObjectKey(obj.kind, obj.schema, obj.name);
            obj.selected = true;
            obj.sizeBytes = tableBytesMap.value(obj.name.toCaseFolded(), 0);
            obj.rowCount = tableRowsMap.value(obj.name.toCaseFolded(), 0);
            if (obj.rowCount <= 0) {
                try {
                    obj.rowCount = queryTableRowCountSafe(*srcDb, scopedSrc, tp.sourceTable, {}, cancel);
                } catch (const std::exception &) {
                }
            }

            QVector<QPair<int, QString>> pkPairs;
            for (const auto &col : tp.targetDefinition.columns) {
                if (col.primaryKey > 0)
                    pkPairs.append({col.primaryKey, col.name});
            }
            std::stable_sort(pkPairs.begin(), pkPairs.end(),
                             [](const auto &a, const auto &b) { return a.first < b.first; });
            for (const auto &p : pkPairs)
                obj.primaryKeyColumns.append(p.second);
            obj.hasPrimaryKey = !obj.primaryKeyColumns.isEmpty();

            for (const QString &fkTarget : tp.foreignKeyTargets)
                obj.dependsOn.append(makeObjectKey(MigrationObjectKind::Table, effSrcSchema, fkTarget));

            // Source DDL
            TableDefinition srcDefStorage;
            const TableDefinition *srcDefPtr = nullptr;
            try {
                if (isSqliteFamily(source.driver)) {
                    const QString q = QStringLiteral("SELECT sql FROM %1.sqlite_schema WHERE type='table' AND name=%2")
                                          .arg(quoteIdentifier(effSrcSchema, source.driver),
                                               sqlStringLiteral(obj.name, source.driver));
                    const QueryResult r = srcDb->execute(q, {1, 4 * 1024 * 1024, 1048576}, cancel);
                    if (r.error.isEmpty() && !r.rows.isEmpty())
                        obj.sourceDdl = r.rows.front().value(0).toString().trimmed();
                } else {
                    const auto pfIt = prefetchedSrcTables.constFind(tp.sourceTable.object);
                    if (pfIt != prefetchedSrcTables.cend()) {
                        srcDefStorage = pfIt.value();
                        srcDefStorage.node = tp.sourceTable;
                    } else {
                        srcDefStorage = readTableDefinition(*srcDb, scopedSrc, tp.sourceTable, cancel, true);
                    }
                    srcDefPtr = &srcDefStorage;
                    if (!srcDefStorage.rawSql.trimmed().isEmpty()) {
                        obj.sourceDdl = srcDefStorage.rawSql.trimmed();
                    } else {
                        try {
                            obj.sourceDdl = createTableSql(scopedSrc, srcDefStorage);
                        } catch (const std::exception &) {
                        }
                    }
                    if (obj.sourceDdl.isEmpty() && isMySqlFamily(source.driver) && srcDb) {
                        const QueryResult showRes = srcDb->execute(
                            QStringLiteral("SHOW CREATE TABLE %1").arg(tableQualifiedName(scopedSrc, tp.sourceTable)),
                            {2, 4 * 1024 * 1024, 1048576}, cancel);
                        if (showRes.error.isEmpty() && !showRes.rows.isEmpty() && showRes.rows.front().size() > 1)
                            obj.sourceDdl = showRes.rows.front().value(1).toString().trimmed();
                    }
                }
            } catch (const std::exception &) {
            }
            if (obj.sourceDdl.isEmpty() && source.driver == target.driver)
                obj.sourceDdl = tp.createTableDdl;

            // Ensure targetColumnName defaults cleanly and target node/FK references point to targetSchema/database.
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
            } else {
                for (auto &cm : tp.columnMappings) {
                    if (cm.targetColumnName.trimmed().isEmpty())
                        cm.targetColumnName = cm.columnName;
                }
            }

            const QStringList objSrcQuals = collectSourceQualifiers(source, plan.sourceSchemas, effSrcSchema);

            tp.targetDefinition.node.kind = QStringLiteral("table");
            tp.targetDefinition.node.object = tp.targetDefinition.node.name = obj.targetName;
            if (isMySqlFamily(target.driver) || isAnalyticalMySql(target.driver)) {
                tp.targetDefinition.node.database = plan.targetSchema;
                tp.targetDefinition.node.schema.clear();
            } else {
                tp.targetDefinition.node.database = scopedDst.database;
                tp.targetDefinition.node.schema = plan.targetSchema;
            }
            tp.targetTable = tp.targetDefinition.node;

            for (auto &tobj : tp.targetDefinition.objects) {
                if (tobj.kind == TableObjectKind::ForeignKey) {
                    normalizeForeignKeyReferenceTarget(tobj, target.driver, plan.targetSchema,
                                                       scopedDst.database, objSrcQuals, Qt::CaseInsensitive);
                } else if (tobj.kind == TableObjectKind::Index && !tobj.constraint) {
                    migration_qrw::disambiguateIndexName(tobj, obj.targetName, plan.targetSchema,
                                                         target.driver, seenIdxNamesBySchema, obj.conversionNotes);
                }
            }

            // Target DDL (Stage 2 only: base table + primary key; secondary indexes & foreign keys run in Stage 4)
            TableDefinition targetDefForDdl = tp.targetDefinition;
            if (!targetDefForDdl.columns.isEmpty()) {
                try {
                    TableDefinition createDef = targetDefForDdl;
                    if (createDef.primaryKeySystemGenerated ||
                        isSystemGeneratedConstraintName(target.driver, createDef.primaryKeyName))
                        createDef.primaryKeyName.clear();
                    tp.createTableDdl = createTableSql(scopedDst, createDef);
                } catch (const std::exception &) {
                }
            }
            obj.splitDdl = buildSplitTableDdl(scopedDst, targetDefForDdl);
            rewriteSplitDdlQualifiers(obj.splitDdl, objSrcQuals, plan.targetSchema,
                                      source.driver, target.driver, plan.caseSensitiveMatching);
            const QString stage2Ddl = composeStage2TableDdl(obj.splitDdl);
            if (!stage2Ddl.isEmpty()) {
                obj.convertedDdl = stage2Ddl;
            } else if (!tp.createTableDdl.trimmed().isEmpty()) {
                obj.convertedDdl = rewriteSchemaAndDatabaseReferences(
                    tp.createTableDdl.trimmed(), objSrcQuals, plan.targetSchema,
                    source.driver, target.driver, plan.caseSensitiveMatching);
            } else {
                obj.convertedDdl = convertObjectDdl(obj.sourceDdl, obj.kind, source.driver, target.driver,
                                                    obj.conversionNotes, obj.conversionStatus);
                obj.convertedDdl = rewriteSchemaAndDatabaseReferences(
                    obj.convertedDdl, objSrcQuals, plan.targetSchema,
                    source.driver, target.driver, plan.caseSensitiveMatching);
            }

            // Add type adaptation notes when column mappings widened/changed.
            for (const auto &cm : tp.columnMappings) {
                if (cm.sourceType.compare(cm.targetType, Qt::CaseInsensitive) != 0 &&
                    source.driver != target.driver) {
                    if (cm.sourceType.contains(QStringLiteral("VARCHAR"), Qt::CaseInsensitive) &&
                        (cm.targetType == QLatin1String("TEXT") || cm.targetType == QLatin1String("CLOB"))) {
                        addUniqueNote(obj.conversionNotes,
                                      quesail::trText(QStringLiteral("字段 %1 (%2 -> %3) 长度限制已适配"))
                                          .arg(cm.columnName, cm.sourceType, cm.targetType));
                        escalateStatus(obj.conversionStatus, DdlConversionStatus::Warning);
                    }
                }
            }

            obj.tablePlan = tp;
            populateTableSubObjects(source, target, obj, objSrcQuals, plan.targetSchema,
                                    plan.caseSensitiveMatching, srcDefPtr);
            const auto preview = buildTableDataSqlPreview(source, scopedDst, obj, dataConflict);
            obj.previewSelectSql = preview.first;
            obj.previewInsertSql = preview.second;

            if (!seenKeys.contains(obj.objectKey)) {
                seenKeys.insert(obj.objectKey);
                allObjects.push_back(std::move(obj));
            }
        }

        // 2. Discover non-table objects across all kinds.
        auto discoverFolder = [&](const QString &folderKind, MigrationObjectKind objKind) {
            if (cancel && cancel->load())
                return;
            QVector<CatalogNode> nodes;
            if (isSqliteFamily(source.driver)) {
                if (objKind == MigrationObjectKind::View)
                    nodes = loadSqliteMasterNodes(*srcDb, effSrcSchema, QStringLiteral("view"), QStringLiteral("view"), cancel);
                else if (objKind == MigrationObjectKind::Trigger)
                    nodes = loadSqliteMasterNodes(*srcDb, effSrcSchema, QStringLiteral("trigger"), QStringLiteral("trigger"), cancel);
            }
            if (nodes.isEmpty()) {
                CatalogNode folder;
                folder.kind = folderKind;
                folder.database = scopedSrc.database;
                folder.schema = effSrcSchema;
                try {
                    const CatalogResult res = loadCatalog(*srcDb, scopedSrc, folder, cancel);
                    if (res.cancelled)
                        return;
                    nodes = res.nodes;
                } catch (const std::exception &) {
                    if (cancel && cancel->load())
                        throw;
                }
            }

            for (const auto &node : nodes) {
                if (cancel && cancel->load())
                    return;
                if (node.kind == QLatin1String("note") || node.kind == QLatin1String("builtin"))
                    continue;
                if (isSystemCatalogNode(source.driver, node))
                    continue;

                const QString objName = node.object.isEmpty() ? node.name : node.object;
                if (objName.isEmpty())
                    continue;

                MigrationObjectPlan obj;
                obj.kind = objKind;
                obj.schema = node.schema.isEmpty() ? effSrcSchema : node.schema;
                obj.name = objName;
                obj.targetName = (objectConflict == ObjectConflictPolicy::Rename)
                                     ? (objName + QStringLiteral("_migrated"))
                                     : objName;
                obj.objectKey = makeObjectKey(objKind, obj.schema, objName, node.detail);
                if (seenKeys.contains(obj.objectKey))
                    continue;

                obj.sourceDdl = readSourceObjectDdl(*srcDb, scopedSrc, node, objKind, cancel);
                if (objKind == MigrationObjectKind::View || objKind == MigrationObjectKind::MaterializedView)
                    obj.semanticAudit = assessViewSemantics(obj.sourceDdl, source.driver, target.driver);
                const auto procCtx = (objKind == MigrationObjectKind::Function ||
                                      objKind == MigrationObjectKind::Procedure ||
                                      objKind == MigrationObjectKind::Trigger)
                                         ? std::optional<migration_proc::ProceduralConversionContext>(
                                               migration_proc::buildProceduralConversionContext(allObjects, effSrcSchema, source.driver))
                                         : std::nullopt;
                obj.convertedDdl = convertObjectDdlWithContext(obj.sourceDdl, objKind, source.driver, target.driver,
                                                               procCtx ? &(*procCtx) : nullptr,
                                                               obj.conversionNotes, obj.conversionStatus);
                const QStringList nonTblSrcQuals = collectSourceQualifiers(source, plan.sourceSchemas, obj.schema);
                obj.convertedDdl = rewriteSchemaAndDatabaseReferences(
                    obj.convertedDdl, nonTblSrcQuals, plan.targetSchema,
                    source.driver, target.driver, plan.caseSensitiveMatching);
                obj.convertedDdl = qualifyUnqualifiedCreateObjectHeader(
                    obj.convertedDdl, objKind, plan.targetSchema, target.driver);
                if (objectConflict == ObjectConflictPolicy::Rename) {
                    obj.convertedDdl = rewriteObjectNameInDdl(
                        obj.convertedDdl, objKind, obj.name, obj.targetName, target.driver);
                }
                obj.selected = true;

                // Extract lexical dependencies
                if (!obj.sourceDdl.isEmpty()) {
                    const auto refs = extractCatalogDependencyReferences(obj.sourceDdl, source.driver, obj.schema);
                    for (const auto &ref : refs) {
                        const QString rSchema = ref.schema.isEmpty() ? obj.schema : ref.schema;
                        if (ref.object.compare(obj.name, Qt::CaseInsensitive) == 0 &&
                            rSchema.compare(obj.schema, Qt::CaseInsensitive) == 0) {
                            continue;
                        }
                        if (ref.functionCall)
                            obj.dependsOn.append(makeObjectKey(MigrationObjectKind::Function, rSchema, ref.object));
                        else if (ref.procedureCall)
                            obj.dependsOn.append(makeObjectKey(MigrationObjectKind::Procedure, rSchema, ref.object));
                        else
                            obj.dependsOn.append(makeObjectKey(MigrationObjectKind::Table, rSchema, ref.object));
                    }
                }
                if (objKind == MigrationObjectKind::Trigger && !node.key.isEmpty())
                    obj.dependsOn.append(makeObjectKey(MigrationObjectKind::Table, obj.schema, node.key));

                seenKeys.insert(obj.objectKey);
                allObjects.push_back(std::move(obj));
            }
        };

        discoverFolder(QStringLiteral("sequences"), MigrationObjectKind::Sequence);
        discoverFolder(QStringLiteral("types"), MigrationObjectKind::Type);
        discoverFolder(QStringLiteral("views"), MigrationObjectKind::View);
        discoverFolder(QStringLiteral("materializedViews"), MigrationObjectKind::MaterializedView);
        discoverFolder(QStringLiteral("functions"), MigrationObjectKind::Function);
        discoverFolder(QStringLiteral("procedures"), MigrationObjectKind::Procedure);
        discoverFolder(QStringLiteral("packages"), MigrationObjectKind::Package);
        discoverFolder(QStringLiteral("triggers"), MigrationObjectKind::Trigger);

        // Oracle / Dameng DbLink discovery
        if (isOracleFamily(source.driver) || source.driver == K::Dameng) {
            try {
                const QString linkSql = QStringLiteral(
                    "SELECT owner, db_link, host FROM all_db_links WHERE owner IN (%1, 'PUBLIC') ORDER BY db_link")
                                            .arg(sqlStringLiteral(effSrcSchema.toUpper(), source.driver));
                const QueryResult lr = srcDb->execute(linkSql, {512, 1024 * 1024, 4096}, cancel);
                if (lr.error.isEmpty()) {
                    for (const auto &row : lr.rows) {
                        const QString linkOwner = row.value(0).toString();
                        const QString linkName = row.value(1).toString();
                        const QString linkHost = row.value(2).toString();
                        if (linkName.isEmpty())
                            continue;
                        MigrationObjectPlan obj;
                        obj.kind = MigrationObjectKind::DbLink;
                        obj.schema = linkOwner.isEmpty() ? effSrcSchema : linkOwner;
                        obj.name = linkName;
                        obj.targetName = (objectConflict == ObjectConflictPolicy::Rename)
                                             ? (linkName + QStringLiteral("_migrated"))
                                             : linkName;
                        obj.objectKey = makeObjectKey(obj.kind, obj.schema, obj.name);
                        if (seenKeys.contains(obj.objectKey))
                            continue;
                        // Never embed passwords or remote usernames in generated DDL.
                        obj.sourceDdl = QStringLiteral("CREATE DATABASE LINK %1 USING '%2';")
                                            .arg(quoteIdentifier(linkName, source.driver), linkHost);
                        obj.convertedDdl = convertObjectDdl(obj.sourceDdl, obj.kind, source.driver, target.driver,
                                                            obj.conversionNotes, obj.conversionStatus);
                        const QStringList linkQuals = collectSourceQualifiers(source, plan.sourceSchemas, obj.schema);
                        obj.convertedDdl = rewriteSchemaAndDatabaseReferences(
                            obj.convertedDdl, linkQuals, plan.targetSchema,
                            source.driver, target.driver, plan.caseSensitiveMatching);
                        seenKeys.insert(obj.objectKey);
                        allObjects.push_back(std::move(obj));
                    }
                }
            } catch (const std::exception &) {
            }
        }
    }

    // 3. Resolve cross-references (referencedBy) against discovered objects.
    QHash<QString, int> keyToIdx;
    QHash<QString, int> schemaNameToIdx;
    for (int i = 0; i < allObjects.size(); ++i) {
        keyToIdx.insert(allObjects[i].objectKey.toCaseFolded(), i);
        schemaNameToIdx.insert((allObjects[i].schema + QLatin1Char('.') + allObjects[i].name).toCaseFolded(), i);
    }

    for (int i = 0; i < allObjects.size(); ++i) {
        QStringList resolvedDeps;
        QSet<QString> depSeen;
        for (const QString &dep : allObjects[i].dependsOn) {
            int targetIdx = keyToIdx.value(dep.toCaseFolded(), -1);
            if (targetIdx < 0) {
                const int firstColon = dep.indexOf(QLatin1Char(':'));
                const int secondColon = dep.indexOf(QLatin1Char(':'), firstColon + 1);
                if (secondColon > firstColon) {
                    const QString schAndObj = dep.mid(firstColon + 1).replace(QLatin1Char(':'), QLatin1Char('.'));
                    targetIdx = schemaNameToIdx.value(schAndObj.toCaseFolded(), -1);
                }
            }
            if (targetIdx >= 0 && targetIdx != i) {
                const QString canonicalDep = allObjects[targetIdx].objectKey;
                if (!depSeen.contains(canonicalDep)) {
                    depSeen.insert(canonicalDep);
                    resolvedDeps.append(canonicalDep);
                    if (!allObjects[targetIdx].referencedBy.contains(allObjects[i].objectKey))
                        allObjects[targetIdx].referencedBy.append(allObjects[i].objectKey);
                }
            } else if (!depSeen.contains(dep)) {
                depSeen.insert(dep);
                resolvedDeps.append(dep);
            }
        }
        allObjects[i].dependsOn = std::move(resolvedDeps);
    }

    // 4. Sort by migration order: Sequence -> Type -> Table (keeping FK topological order) -> View -> MV -> Function/Procedure/Package -> Trigger -> DbLink.
    std::stable_sort(allObjects.begin(), allObjects.end(),
                     [](const MigrationObjectPlan &a, const MigrationObjectPlan &b) {
                         return objectKindOrderRank(a.kind) < objectKindOrderRank(b.kind);
                     });

    plan.objects = std::move(allObjects);
    if (source.driver != target.driver || isOracleFamily(target.driver) ||
        target.driver == K::Dameng || target.driver == K::Db2 || isPostgresFamily(target.driver)) {
        applyIdentifierCaseAndSchemaPolicy(source, target, plan, plan.identifierCasePolicy, plan.caseSensitiveMatching);
    }
    return plan;
}


} // namespace quesail
