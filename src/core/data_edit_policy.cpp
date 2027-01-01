#include "data_edit_policy.hpp"

#include "databend_table.hpp"
#include "dremio.hpp"
#include "ignite2_objects.hpp"
#include "ignite3_objects.hpp"
#include "jdbc_catalog.hpp"
#include "quesail/access.hpp"
#include "quesail/analytical_jdbc.hpp"
#include "quesail/bigquery.hpp"
#include "quesail/cnosdb.hpp"
#include "quesail/database_scope.hpp"
#include "quesail/hana.hpp"
#include "quesail/i18n.hpp"
#include "quesail/informix.hpp"
#include "quesail/intersystems.hpp"
#include "quesail/iotdb.hpp"
#include "quesail/manticore.hpp"
#include "quesail/olap_workbench.hpp"
#include "quesail/spanner.hpp"
#include "quesail/tdengine.hpp"

#include <QDate>
#include <QDateTime>
#include <QHash>
#include <QRegularExpression>
#include <algorithm>
#include <cmath>
#include <mutex>

namespace quesail {
namespace {

using K = DatabaseKind;

bool computeUsesDriverEditTransaction(K kind) {
    if (kind == K::Ignite2 || isInterSystems(kind))
        return true;
    return usesInformixObjectCatalog(kind) || usesVerifiedJdbcBaseTables(kind) ||
           kind == K::Firebird || kind == K::HsqlDb || kind == K::Derby || kind == K::Ignite3 ||
           isH2Family(kind) || kind == K::Db2 || isSpanner(kind) || kind == K::SapHana ||
           kind == K::Vertica || kind == K::Teradata || kind == K::Exasol || kind == K::GBase8a ||
           kind == K::Phoenix || usesSchemaOnlyJdbc(kind) || usesPostgresJdbcBindings(kind) ||
           kind == K::OceanBaseOracle || usesGaussWireCatalog(kind) ||
           usesPostgresCoordinator(kind) || kind == K::Snowflake || kind == K::DatabricksSql;
}

bool computeExplicitNullsLast(K kind) {
    return usesVerifiedJdbcBaseTables(kind) || kind == K::DuckDb || kind == K::HsqlDb ||
           kind == K::Derby || isH2Family(kind) || kind == K::Db2 || usesSchemaOnlyJdbc(kind) ||
           usesPostgresJdbcBindings(kind);
}

bool computeSupportsDataEditing(K kind, bool usesDriverTx) {
    return isGenericJdbc(kind) || kind == K::KwDb || kind == K::SQLite || kind == K::DuckDb ||
           kind == K::Access || kind == K::ManticoreSearch || kind == K::BigQuery ||
           usesTranswarpWarehouse(kind) || kind == K::Hive || usesSparkObjectDialect(kind) ||
           kind == K::Impala || usesNativePostgres(kind) || isMySqlFamily(kind) ||
           kind == K::Oracle || kind == K::SQLServer || usesDriverTx;
}

bool computeSupportsDataBrowsing(K kind, bool supportsEdit) {
    if (isGenericJdbc(kind) || isStreamingSql(kind))
        return true;
    return supportsEdit || kind == K::Dremio || kind == K::CnosDb || kind == K::IoTDb ||
           kind == K::Tdengine || kind == K::QuestDb || hasAnalyticalJdbcWorkbench(kind) ||
           hasOlapWorkbench(kind) || kind == K::Databend || kind == K::Kylin || kind == K::Hive ||
           kind == K::ClickHouse || isTrinoFamily(kind) || isCqlFamily(kind);
}

QString computeRowLockSuffix(K kind) {
    if (kind == K::Cloudberry || kind == K::Doltgres || kind == K::Redshift)
        return {};
    if (usesVerifiedJdbcBaseTables(kind) || usesOracleSql(kind) || usesSchemaOnlyJdbc(kind) ||
        usesPostgresJdbcBindings(kind))
        return QStringLiteral(" FOR UPDATE NOWAIT");
    if (kind == K::Firebird)
        return QStringLiteral(" WITH LOCK");
    if (kind == K::Db2)
        return QStringLiteral(" WITH RS USE AND KEEP UPDATE LOCKS");
    if (usesNativePostgres(kind) || kind == K::KwDb ||
        (isMySqlFamily(kind) && kind != K::Dolt) || isH2Family(kind))
        return QStringLiteral(" FOR UPDATE");
    return {};
}

QString computePrimaryKeyImmutableReason(K kind) {
    if (kind == K::Phoenix)
        return QStringLiteral("Phoenix 行键在记录创建后固定。");
    if (kind == K::Ignite3 || kind == K::Ignite2)
        return QStringLiteral("Ignite 数据页不能更新现有主键值。");
    if (kind == K::GBase8a)
        return QStringLiteral("GBase 8a 全局 HASH 主键值不可更新。");
    if (isSpanner(kind))
        return QStringLiteral("Spanner 不能在 UPDATE 中修改主键。");
    if (kind == K::Redshift)
        return QStringLiteral("Redshift 主键字段请通过原生 SQL 修改。");
    return {};
}

DataRowIdentityMode computeNoPkRowIdentityMode(K kind) {
    if (kind == K::Oracle)
        return DataRowIdentityMode::OracleRowId;
    if (kind == K::Dameng)
        return DataRowIdentityMode::DamengRowId;
    if (kind == K::SQLite)
        return DataRowIdentityMode::SqliteRowId;
    if (kind == K::DuckDb)
        return DataRowIdentityMode::DuckDbRowId;
    if (isInterSystems(kind))
        return DataRowIdentityMode::InterSystemsId;
    if ((usesNativePostgres(kind) && kind != K::Doltgres && !isDistributedPostgres(kind) &&
         !usesPostgresCoordinator(kind)) ||
        kind == K::OpenGauss || kind == K::GaussDb || kind == K::Kingbase ||
        kind == K::Vastbase || kind == K::HighGo) {
        return DataRowIdentityMode::PostgresCtid;
    }
    return DataRowIdentityMode::None;
}

bool computeSupportsDefaultOnUpdate(K kind) {
    if (kind == K::SQLite)
        return false;
    return usesNativePostgres(kind) || usesPostgresJdbcBindings(kind) ||
           kind == K::OpenGauss || kind == K::GaussDb || kind == K::Kingbase ||
           kind == K::Vastbase || kind == K::HighGo || isMySqlFamily(kind) ||
           kind == K::SQLServer || kind == K::Oracle || kind == K::Dameng ||
           kind == K::OceanBaseOracle || kind == K::YashanDb || kind == K::Db2 ||
           kind == K::Firebird || kind == K::DuckDb || kind == K::DatabricksSql ||
           usesTranswarpWarehouse(kind) || isInterSystems(kind) || isH2Family(kind) ||
           kind == K::HsqlDb || kind == K::Derby || usesVerifiedJdbcBaseTables(kind) ||
           isSpanner(kind) || kind == K::Vertica || kind == K::Teradata ||
           kind == K::Exasol || kind == K::GBase8a || kind == K::Phoenix ||
           kind == K::KwDb || usesInformixObjectCatalog(kind);
}

DataEditDialectPolicy buildPolicyForKind(K kind) {
    DataEditDialectPolicy policy;
    policy.usesDriverTransaction = computeUsesDriverEditTransaction(kind);
    policy.explicitNullsLast = computeExplicitNullsLast(kind);
    policy.supportsDirectTableEditing = computeSupportsDataEditing(kind, policy.usesDriverTransaction);
    policy.supportsTableBrowsing = computeSupportsDataBrowsing(kind, policy.supportsDirectTableEditing);
    policy.supportsDefaultOnUpdate = computeSupportsDefaultOnUpdate(kind);
    policy.isCqlFamily = isCqlFamily(kind);
    policy.isWarehouseAnalytical =
        kind == K::ClickHouse || isTrinoFamily(kind) || kind == K::Databend || hasOlapWorkbench(kind);
    policy.noPkRowIdentityMode = computeNoPkRowIdentityMode(kind);
    if (kind == K::SQLServer)
        policy.tableLockHint = QStringLiteral(" WITH (UPDLOCK, HOLDLOCK)");
    policy.rowLockSuffix = computeRowLockSuffix(kind);
    policy.primaryKeyImmutableReason = computePrimaryKeyImmutableReason(kind);
    return policy;
}

bool isSignedIntegerVariantType(int type) {
    return type == QMetaType::SChar || type == QMetaType::Short || type == QMetaType::Int ||
           type == QMetaType::Long || type == QMetaType::LongLong;
}

bool isUnsignedIntegerVariantType(int type) {
    return type == QMetaType::UChar || type == QMetaType::UShort || type == QMetaType::UInt ||
           type == QMetaType::ULong || type == QMetaType::ULongLong;
}

bool isFloatingVariantType(int type) {
    return type == QMetaType::Float || type == QMetaType::Double;
}

bool isDateTimeVariantType(int type) {
    return type == QMetaType::QDate || type == QMetaType::QTime || type == QMetaType::QDateTime;
}

} // namespace

const DataEditDialectPolicy &dataEditDialectPolicy(DatabaseKind kind) {
    static std::mutex mutex;
    static QHash<int, DataEditDialectPolicy> registry;
    std::lock_guard<std::mutex> lock(mutex);
    const int key = int(kind);
    auto it = registry.find(key);
    if (it == registry.end())
        it = registry.insert(key, buildPolicyForKind(kind));
    return it.value();
}

namespace data_edit_detail {

[[noreturn]] void failEdit(const QString &message) {
    throw std::runtime_error(message.toStdString());
}

QueryResult checkBoundQuery(Database &db, const QString &sql, const QVector<QVariant> &args,
                            const Cancellation &cancel, QueryLimits limits) {
    if (cancel->load())
        failEdit(QStringLiteral("操作已停止"));
    auto r = db.executeBound(sql, args, limits, cancel);
    if (r.cancelled)
        failEdit(QStringLiteral("操作已停止"));
    if (!r.error.isEmpty())
        failEdit(r.error);
    return r;
}

QString bindParam(QVector<QVariant> &args, const QVariant &value, DatabaseKind k) {
    args << value;
    if (k == K::ClickHouse)
        return QStringLiteral("{ndg_b%1:String}").arg(args.size());
    const bool usesDriverTx = dataEditDialectPolicy(k).usesDriverTransaction;
    if (isGenericJdbc(k) || k == K::SQLServer || k == K::Access || k == K::BigQuery ||
        isTrinoFamily(k) || usesTranswarpWarehouse(k) || k == K::Hive ||
        usesSparkObjectDialect(k) || k == K::Impala || (usesDriverTx && !usesNativePostgres(k))) {
        return QStringLiteral("?");
    }
    const QString prefix =
        (usesNativePostgres(k) || isStreamingSql(k) || k == K::DuckDb || k == K::QuestDb || k == K::KwDb)
            ? QStringLiteral("$")
        : k == K::Oracle ? QStringLiteral(":")
                         : QStringLiteral("?");
    return prefix + QString::number(args.size());
}

QString bindTypedColumn(QVector<QVariant> &args, const QVariant &value, DatabaseKind k,
                        const TableColumn &column) {
    if (k == K::Dremio)
        return dremioScalarSql(value, column.type);
    if (k == K::Phoenix)
        return phoenixScalarSql(value, column.type);
    auto marker = bindParam(args, value, k);
    if (usesInformixObjectCatalog(k)) {
        static const QRegularExpression parenSpec(QStringLiteral(R"(\([^)]*\))"));
        QString base = column.type;
        base.remove(parenSpec);
        base = base.simplified().toUpper();
        const bool isDate = (base == QLatin1String("DATE"));
        const bool isTimestamp = (base == QLatin1String("DATETIME") || base.startsWith(QLatin1String("DATETIME ")) ||
                                  base == QLatin1String("TIMESTAMP") || base.startsWith(QLatin1String("TIMESTAMP ")));
        if (isDate || isTimestamp) {
            const int jdbcType = isDate ? 91 : 93;
            if (isNullValue(value)) {
                args.last() = QVariant::fromValue(JdbcTypedParameter{jdbcType, QVariant{}});
            } else if (isDate) {
                QString normalized;
                if (value.userType() == QMetaType::QDate) {
                    normalized = value.toDate().toString(Qt::ISODate);
                } else if (value.userType() == QMetaType::QDateTime) {
                    normalized = value.toDateTime().date().toString(Qt::ISODate);
                } else {
                    normalized = value.toString().trimmed();
                    static const QRegularExpression slashDate(QStringLiteral(R"(^(\d{4})/(\d{1,2})/(\d{1,2})(.*)$)"));
                    const auto slashMatch = slashDate.match(normalized);
                    if (slashMatch.hasMatch()) {
                        normalized = slashMatch.captured(1) + QLatin1Char('-') +
                                     slashMatch.captured(2) + QLatin1Char('-') +
                                     slashMatch.captured(3) + slashMatch.captured(4);
                    }
                    static const QRegularExpression dateWithTime(
                        QStringLiteral(R"(^(\d{4}-\d{1,2}-\d{1,2})[ T]\d{1,2}:\d{2}(?::\d{2}(?:\.\d+)?)?$)"));
                    const auto dtMatch = dateWithTime.match(normalized);
                    if (dtMatch.hasMatch())
                        normalized = dtMatch.captured(1);
                }
                args.last() = QVariant::fromValue(JdbcTypedParameter{91, normalized});
            } else {
                QString normalized;
                if (value.userType() == QMetaType::QDateTime) {
                    const QDateTime dt = value.toDateTime();
                    normalized = dt.time().msec() == 0
                        ? dt.toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"))
                        : dt.toString(QStringLiteral("yyyy-MM-dd HH:mm:ss.zzz"));
                } else if (value.userType() == QMetaType::QDate) {
                    normalized = value.toDate().toString(Qt::ISODate) + QStringLiteral(" 00:00:00");
                } else {
                    normalized = value.toString().trimmed();
                    normalized.replace(QLatin1Char('T'), QLatin1Char(' '));
                    static const QRegularExpression slashTs(QStringLiteral(R"(^(\d{4})/(\d{1,2})/(\d{1,2})(.*)$)"));
                    const auto slashMatch = slashTs.match(normalized);
                    if (slashMatch.hasMatch()) {
                        normalized = slashMatch.captured(1) + QLatin1Char('-') +
                                     slashMatch.captured(2) + QLatin1Char('-') +
                                     slashMatch.captured(3) + slashMatch.captured(4);
                    }
                    static const QRegularExpression dateOnly(QStringLiteral(R"(^\d{4}-\d{1,2}-\d{1,2}$)"));
                    static const QRegularExpression hourMin(QStringLiteral(R"(^\d{4}-\d{1,2}-\d{1,2} \d{1,2}:\d{2}$)"));
                    if (dateOnly.match(normalized).hasMatch())
                        normalized += QStringLiteral(" 00:00:00");
                    else if (hourMin.match(normalized).hasMatch())
                        normalized += QStringLiteral(":00");
                }
                args.last() = QVariant::fromValue(JdbcTypedParameter{93, normalized});
            }
            return marker;
        }
    }
    if (usesPostgresJdbcBindings(k) || k == K::Db2 || isH2Family(k) ||
        k == K::HsqlDb || k == K::Derby) {
        static const QRegularExpression parenSpec(QStringLiteral(R"(\([^)]*\))"));
        QString fullType = column.type;
        fullType.remove(parenSpec);
        fullType = fullType.simplified().toUpper();
        const QString base = fullType.section(QLatin1Char(' '), 0, 0);
        if (usesPostgresJdbcBindings(k) &&
            (base == QLatin1String("JSONB") || base == QLatin1String("JSON") || base == QLatin1String("UUID"))) {
            return QStringLiteral("CAST(%1 AS %2)").arg(marker, base);
        }
        if (value.userType() != qMetaTypeId<JdbcTypedParameter>()) {
            if (base == QLatin1String("NUMERIC") || base == QLatin1String("DECIMAL")) {
                if (isNullValue(value)) {
                    args.last() = QVariant::fromValue(JdbcTypedParameter{2, QVariant{}});
                    return marker;
                }
                if (value.userType() == QMetaType::QString) {
                    const QString num = value.toString().trimmed();
                    static const QRegularExpression decRx(QStringLiteral(R"(^[+-]?(?:\d+(?:\.\d+)?|\.\d+)$)"));
                    if (decRx.match(num).hasMatch()) {
                        args.last() = QVariant::fromValue(JdbcTypedParameter{2, num});
                        return marker;
                    }
                }
            } else if (fullType == QLatin1String("DATE")) {
                if (isNullValue(value)) {
                    args.last() = QVariant::fromValue(JdbcTypedParameter{91, QVariant{}});
                    return marker;
                }
                QString dateStr;
                if (value.userType() == QMetaType::QDate) {
                    dateStr = value.toDate().toString(Qt::ISODate);
                } else if (value.userType() == QMetaType::QDateTime) {
                    dateStr = value.toDateTime().date().toString(Qt::ISODate);
                } else if (value.userType() == QMetaType::QString) {
                    dateStr = value.toString().trimmed();
                    static const QRegularExpression dtHeadRx(
                        QStringLiteral(R"(^(\d{4}-\d{2}-\d{2})(?:[ T]\d{2}:\d{2}(?::\d{2}(?:\.\d+)?)?)?$)"));
                    const auto dm = dtHeadRx.match(dateStr);
                    if (dm.hasMatch())
                        dateStr = dm.captured(1);
                    else
                        dateStr.clear();
                }
                static const QRegularExpression isoDateRx(QStringLiteral(R"(^(\d{4})-(\d{2})-(\d{2})$)"));
                const auto im = isoDateRx.match(dateStr);
                if (im.hasMatch()) {
                    const int y = im.captured(1).toInt();
                    const int m = im.captured(2).toInt();
                    const int d = im.captured(3).toInt();
                    if (y > 0 && QDate(y, m, d).isValid()) {
                        args.last() = QVariant::fromValue(JdbcTypedParameter{91, dateStr});
                        return marker;
                    }
                }
            } else if (fullType == QLatin1String("TIME") || fullType == QLatin1String("TIME WITHOUT TIME ZONE")) {
                if (isNullValue(value)) {
                    args.last() = QVariant::fromValue(JdbcTypedParameter{92, QVariant{}});
                    return marker;
                }
                QString timeStr;
                if (value.userType() == QMetaType::QTime) {
                    const QTime t = value.toTime();
                    timeStr = t.msec() == 0
                        ? t.toString(QStringLiteral("HH:mm:ss"))
                        : t.toString(QStringLiteral("HH:mm:ss.zzz"));
                } else if (value.userType() == QMetaType::QString) {
                    timeStr = value.toString().trimmed();
                }
                static const QRegularExpression isoTimeRx(QStringLiteral(R"(^\d{2}:\d{2}:\d{2}(?:\.\d{1,9})?$)"));
                if (isoTimeRx.match(timeStr).hasMatch()) {
                    args.last() = QVariant::fromValue(JdbcTypedParameter{92, timeStr});
                    return marker;
                }
            } else if (fullType == QLatin1String("TIMESTAMP") ||
                       fullType == QLatin1String("TIMESTAMP WITHOUT TIME ZONE")) {
                if (isNullValue(value)) {
                    args.last() = QVariant::fromValue(JdbcTypedParameter{93, QVariant{}});
                    return marker;
                }
                QString tsStr;
                if (value.userType() == QMetaType::QDateTime) {
                    const QDateTime dt = value.toDateTime();
                    tsStr = dt.time().msec() == 0
                        ? dt.toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"))
                        : dt.toString(QStringLiteral("yyyy-MM-dd HH:mm:ss.zzz"));
                } else if (value.userType() == QMetaType::QDate) {
                    tsStr = value.toDate().toString(Qt::ISODate) + QStringLiteral(" 00:00:00");
                } else if (value.userType() == QMetaType::QString) {
                    tsStr = value.toString().trimmed();
                    tsStr.replace(QLatin1Char('T'), QLatin1Char(' '));
                    static const QRegularExpression dateOnlyRx(QStringLiteral(R"(^\d{4}-\d{2}-\d{2}$)"));
                    static const QRegularExpression hourMinRx(QStringLiteral(R"(^\d{4}-\d{2}-\d{2} \d{2}:\d{2}$)"));
                    if (dateOnlyRx.match(tsStr).hasMatch())
                        tsStr += QStringLiteral(" 00:00:00");
                    else if (hourMinRx.match(tsStr).hasMatch())
                        tsStr += QStringLiteral(":00");
                }
                static const QRegularExpression isoTsRx(
                    QStringLiteral(R"(^(\d{4})-(\d{2})-(\d{2}) \d{2}:\d{2}:\d{2}(?:\.\d{1,9})?$)"));
                const auto tm = isoTsRx.match(tsStr);
                if (tm.hasMatch()) {
                    const int y = tm.captured(1).toInt();
                    const int m = tm.captured(2).toInt();
                    const int d = tm.captured(3).toInt();
                    if (y > 0 && QDate(y, m, d).isValid()) {
                        args.last() = QVariant::fromValue(JdbcTypedParameter{93, tsStr});
                        return marker;
                    }
                }
            }
        }
    }
    if (k == K::Ignite2)
        return ignite2BoundValue(marker, args.last(), column);
    if (k == K::Ignite3)
        return ignite3BoundValue(marker, args.last(), column);
    if (k == K::Redshift && jdbcEditableScalarColumn(column)) {
        const auto type = column.type.simplified().toUpper();
        static const QRegularExpression valid(R"(\A[A-Z][A-Z0-9 ]*(?:\([0-9]+(?:,\s*[0-9]+)?\))?\z)");
        if (!valid.match(type).hasMatch())
            failEdit(QStringLiteral("无法验证 Redshift 字段类型。"));
        return "CAST(" + marker + " AS " + type + ")";
    }
    if (k == K::SapHana) {
        if (!hanaScalarColumn(column))
            failEdit(QStringLiteral("请选择支持绑定值的 SAP HANA 标量字段。"));
        const auto type = column.type.trimmed().toUpper();
        static const QRegularExpression valid(R"(\A[A-Z][A-Z0-9]*(?:\([0-9]+(?:,\s*[0-9]+)?\))?\z)");
        if (!valid.match(type).hasMatch())
            failEdit(QStringLiteral("无法验证 SAP HANA 字段类型。"));
        if (type.startsWith("BINARY") || type.startsWith("VARBINARY"))
            return marker;
        return "CAST(" + marker + " AS " + type + ")";
    }
    if (k == K::Materialize && column.type.compare("bytea", Qt::CaseInsensitive) == 0 &&
        !isNullValue(value) && value.userType() != QMetaType::QByteArray) {
        const auto hex = value.toString().trimmed();
        static const QRegularExpression bytes(R"(\A(?:[0-9A-Fa-f]{2})*\z)");
        if (!bytes.match(hex).hasMatch())
            failEdit(QStringLiteral("二进制字段请输入十六进制值。"));
        args.last() = QByteArray::fromHex(hex.toLatin1());
    }
    if (k == K::SpannerPostgres) {
        if (!spannerPostgresScalarColumn(column))
            failEdit(QStringLiteral("请选择可绑定的 Spanner PostgreSQL 标量字段。"));
        const auto type = column.type.simplified().toLower().section('(', 0, 0);
        if (type == "bytea") {
            if (!isNullValue(value) && value.userType() != QMetaType::QByteArray) {
                const auto hex = value.toString().trimmed();
                static const QRegularExpression bytes(R"(\A(?:[0-9A-Fa-f]{2})*\z)");
                if (!bytes.match(hex).hasMatch())
                    failEdit(QStringLiteral("二进制字段请输入十六进制值。"));
                args.last() = QByteArray::fromHex(hex.toLatin1());
            }
            return marker;
        }
        if (type == "text" || type == "varchar" || type == "character varying")
            return marker;
        return "CAST(" + marker + " AS " + type + ")";
    }
    if (k == K::Spanner) {
        if (!spannerScalarColumn(column))
            failEdit(QStringLiteral("请选择支持绑定值的 Spanner 标量字段。"));
        const auto type = column.type.section('(', 0, 0).toUpper();
        if (type == "BYTES" || type == "STRING")
            return marker;
        return "CAST(" + marker + " AS " + type + ")";
    }
    if (k == K::Snowflake && !isNullValue(value)) {
        const auto type = column.type.section('(', 0, 0).trimmed().toUpper();
        if (type == "VARIANT")
            return "PARSE_JSON(" + marker + ")";
        if (type == "OBJECT" || type == "ARRAY")
            return "CAST(PARSE_JSON(" + marker + ") AS " + type + ")";
        if (QStringList{"NUMBER", "DECIMAL", "NUMERIC", "DOUBLE", "FLOAT", "REAL", "BOOLEAN",
                        "DATE", "TIME", "TIMESTAMP_NTZ", "TIMESTAMP_LTZ", "TIMESTAMP_TZ"}
                .contains(type)) {
            static const QRegularExpression typed(R"(^[A-Z_]+(?:\([0-9]{1,2}(?:,\s*[0-9]{1,2})?\))?$)");
            if (!typed.match(column.type.toUpper()).hasMatch())
                failEdit(QStringLiteral("无法验证 Snowflake 字段类型。"));
            return "CAST(" + marker + " AS " + column.type + ")";
        }
    }
    if (k == K::DatabricksSql && !isNullValue(value)) {
        const auto type = column.type.trimmed().toUpper();
        static const QRegularExpression scalar(
            R"(^(?:TINYINT|SMALLINT|INT|INTEGER|BIGINT|FLOAT|DOUBLE|REAL|BOOLEAN|DATE|TIMESTAMP(?:_NTZ|_LTZ)?|DECIMAL(?:\([0-9]{1,2},\s*[0-9]{1,2}\))?)$)");
        if (scalar.match(type).hasMatch())
            return "CAST(" + marker + " AS " + type + ")";
        if (type == "VARIANT")
            return "PARSE_JSON(" + marker + ")";
        if (type == "BINARY" && value.userType() != QMetaType::QByteArray) {
            const auto hex = value.toString().trimmed();
            static const QRegularExpression hexBytes(R"(^(?:[0-9a-fA-F]{2})*$)");
            if (!hexBytes.match(hex).hasMatch())
                failEdit(QStringLiteral("二进制字段请输入十六进制值。"));
            return "UNHEX(" + marker + ")";
        }
    }
    if (k == K::ClickHouse) {
        const auto type = bindParam(args, column.type, k);
        return clickHouseTypedFilterExpression(column.type, marker, type);
    }
    if (isTrinoFamily(k)) {
        if (!trinoScalarType(column.type))
            failEdit(QStringLiteral("此列类型不支持按值比较，请使用自定义 WHERE。"));
        if (column.type.compare("varbinary", Qt::CaseInsensitive) == 0 && !isNullValue(value) &&
            value.userType() != QMetaType::QByteArray) {
            static const QRegularExpression hex(R"(\A(?:[0-9A-Fa-f]{2})*\z)");
            if (!hex.match(value.toString()).hasMatch())
                failEdit(QStringLiteral("二进制字段请输入十六进制值。"));
            args.last() = QByteArray::fromHex(value.toString().toLatin1());
        }
        return "CAST(" + marker + " AS " + column.type + ")";
    }
    if ((!usesOracleSql(k) && !usesSchemaOnlyJdbc(k)) || isNullValue(value))
        return marker;
    const auto type = column.type.trimmed().toUpper();
    if (k == K::Dameng) {
        const auto base = type.section('(', 0, 0).trimmed();
        if (QStringList{"NUMBER", "NUMERIC", "DECIMAL", "BIGINT"}.contains(base))
            args.last() = QVariant::fromValue(OracleInput{OracleInputKind::Number, value.toByteArray()});
        else if (base == "BLOB" || base == "IMAGE")
            args.last() = QVariant::fromValue(OracleInput{OracleInputKind::Blob, value.toByteArray()});
        else if (base == "CLOB" || base == "TEXT")
            args.last() = QVariant::fromValue(OracleInput{OracleInputKind::Clob, value.toByteArray()});
        return marker;
    }
    if (type == "DATE")
        return "TO_DATE(" + marker + (value.toString().size() == 10 ? ", 'YYYY-MM-DD')" : ", 'YYYY-MM-DD HH24:MI:SS')");
    if (type.startsWith("TIMESTAMP")) {
        if (type.contains("WITH TIME ZONE"))
            return "TO_TIMESTAMP_TZ(" + marker + ", 'YYYY-MM-DD HH24:MI:SS.FF9 TZH:TZM')";
        return "TO_TIMESTAMP(" + marker + ", 'YYYY-MM-DD HH24:MI:SS.FF9')";
    }
    const auto base = type.section('(', 0, 0).trimmed();
    if (base == "NUMBER" || (k == K::YashanDb && QStringList{"NUMERIC", "DECIMAL"}.contains(base)))
        args.last() = QVariant::fromValue(OracleInput{OracleInputKind::Number, value.toByteArray()});
    else if (type == "BLOB" || type == "CLOB" || type == "NCLOB")
        args.last() = QVariant::fromValue(
            OracleInput{type == "BLOB" ? OracleInputKind::Blob : type == "CLOB" ? OracleInputKind::Clob : OracleInputKind::NationalClob,
                        value.toByteArray()});
    return marker;
}

QString dataIdentifier(QString name, DatabaseKind kind) {
    if (kind == K::BigQuery)
        return bigQueryIdentifier(name);
    if (kind == K::Access)
        return accessIdentifier(name);
    if (kind == K::ClickHouse) {
        name.replace("\\", "\\\\").replace("`", "\\`");
        return "`" + name + "`";
    }
    return quoteIdentifier(name, kind);
}

QStringList quotedColumnNames(const TableDefinition &d, DatabaseKind kind) {
    QStringList result;
    for (const auto &column : d.columns)
        result << (kind == K::Phoenix ? phoenixColumnName(column) : dataIdentifier(column.name, kind));
    return result;
}

bool equalValue(const QVariant &a, const QVariant &b) {
    if (isNullValue(a) || isNullValue(b))
        return isNullValue(a) && isNullValue(b);
    const int ta = a.userType();
    const int tb = b.userType();
    if (ta == tb)
        return a == b;
    if (ta == QMetaType::QByteArray || tb == QMetaType::QByteArray ||
        ta == QMetaType::Bool || tb == QMetaType::Bool)
        return false;

    const bool signedA = isSignedIntegerVariantType(ta);
    const bool unsignedA = isUnsignedIntegerVariantType(ta);
    const bool signedB = isSignedIntegerVariantType(tb);
    const bool unsignedB = isUnsignedIntegerVariantType(tb);
    if ((signedA || unsignedA) && (signedB || unsignedB)) {
        if (signedA && signedB)
            return a.toLongLong() == b.toLongLong();
        if (unsignedA && unsignedB)
            return a.toULongLong() == b.toULongLong();
        const qint64 s = signedA ? a.toLongLong() : b.toLongLong();
        const quint64 u = unsignedA ? a.toULongLong() : b.toULongLong();
        return s >= 0 && static_cast<quint64>(s) == u;
    }

    auto matchIntAndString = [](const QVariant &intVar, bool isSigned, const QString &str) {
        if (str.isEmpty() || str.trimmed() != str)
            return false;
        bool ok = false;
        if (isSigned) {
            const qint64 parsed = str.toLongLong(&ok);
            return ok && str == QString::number(parsed) && parsed == intVar.toLongLong();
        }
        const quint64 parsed = str.toULongLong(&ok);
        return ok && str == QString::number(parsed) && parsed == intVar.toULongLong();
    };
    if ((signedA || unsignedA) && tb == QMetaType::QString)
        return matchIntAndString(a, signedA, b.toString());
    if ((signedB || unsignedB) && ta == QMetaType::QString)
        return matchIntAndString(b, signedB, a.toString());

    const bool floatA = isFloatingVariantType(ta);
    const bool floatB = isFloatingVariantType(tb);
    if ((floatA && (floatB || signedB || unsignedB)) ||
        (floatB && (signedA || unsignedA))) {
        const double da = a.toDouble();
        const double db = b.toDouble();
        return std::isfinite(da) && std::isfinite(db) && da == db;
    }
    auto matchFloatAndString = [](double numVal, const QString &str) {
        if (!std::isfinite(numVal) || str.isEmpty() || str.trimmed() != str)
            return false;
        bool ok = false;
        const double parsed = str.toDouble(&ok);
        return ok && std::isfinite(parsed) && parsed == numVal;
    };
    if (floatA && tb == QMetaType::QString)
        return matchFloatAndString(a.toDouble(), b.toString());
    if (floatB && ta == QMetaType::QString)
        return matchFloatAndString(b.toDouble(), a.toString());

    if (isDateTimeVariantType(ta) && tb == QMetaType::QString)
        return a.toString() == b.toString();
    if (isDateTimeVariantType(tb) && ta == QMetaType::QString)
        return b.toString() == a.toString();

    return false;
}

int findDataColumn(const TableDefinition &schema, const QString &name) {
    for (int i = 0; i < schema.columns.size(); ++i)
        if (schema.columns[i].name == name)
            return i;
    failEdit(quesail::trText(QString("字段“%1”已不存在，请检查筛选与排序")).arg(name));
}

QVector<DataOrder> resolveOrder(const TableDefinition &schema, const DataPageRequest &request,
                                const QVector<int> &keys) {
    if (request.order.size() > maxDataSortTerms)
        failEdit(QStringLiteral("排序字段数量超出上限"));
    QVector<DataOrder> order;
    QSet<int> seen;
    for (const auto &sort : request.order) {
        const auto column = findDataColumn(schema, sort.column);
        if (seen.contains(column))
            failEdit(QStringLiteral("同一字段只能参加一次排序"));
        seen.insert(column);
        order << DataOrder{column, sort.descending};
    }
    if (order.isEmpty()) {
        if (request.sortColumn < -1 || request.sortColumn >= schema.columns.size())
            failEdit(QStringLiteral("排序字段无效"));
        if (request.sortColumn >= 0) {
            seen.insert(request.sortColumn);
            order << DataOrder{request.sortColumn, request.descending};
        }
    }
    const bool defaultDescending = order.isEmpty() && request.descending;
    for (const auto key : keys)
        if (!seen.contains(key))
            order << DataOrder{key, defaultDescending};
    return order;
}

QString filterPredicate(const QString &column, const TableColumn &info, DataFilter condition,
                        const QVariant &value, QVector<QVariant> &args, DatabaseKind kind) {
    QString comparison;
    switch (condition) {
    case DataFilter::Equal: comparison = QStringLiteral(" = "); break;
    case DataFilter::NotEqual: comparison = QStringLiteral(" <> "); break;
    case DataFilter::Less: comparison = QStringLiteral(" < "); break;
    case DataFilter::Greater: comparison = QStringLiteral(" > "); break;
    case DataFilter::AtMost: comparison = QStringLiteral(" <= "); break;
    case DataFilter::AtLeast: comparison = QStringLiteral(" >= "); break;
    case DataFilter::IsNull: return column + QStringLiteral(" IS NULL");
    case DataFilter::IsNotNull: return column + QStringLiteral(" IS NOT NULL");
    case DataFilter::Contains:
    case DataFilter::StartsWith: {
        if (isGenericJdbc(kind)) {
            const auto type = info.type.section('(', 0, 0).simplified().toUpper();
            if (!QStringList{"CHAR", "NCHAR", "VARCHAR", "VARCHAR2", "NVARCHAR", "NVARCHAR2", "CHARACTER",
                             "CHARACTER VARYING", "LONGVARCHAR", "TEXT", "CLOB", "NCLOB"}
                     .contains(type)) {
                failEdit(QStringLiteral("通用 JDBC 的包含和开头筛选适用于字符字段。"));
            }
            auto pattern = value.toString().replace("!", "!!").replace("%", "!%").replace("_", "!_");
            if (condition == DataFilter::Contains)
                pattern.prepend('%');
            pattern.append('%');
            return column + " LIKE " + bindParam(args, pattern, kind) + " ESCAPE '!'";
        }
        if (hasOlapWorkbench(kind)) {
            const auto text = olapString(value.toString());
            return "INSTR(CAST(" + column + " AS STRING), " + text + ")" +
                   (condition == DataFilter::Contains ? " > 0" : " = 1");
        }
        if (kind == K::Databend) {
            const auto text = databendString(value.toString());
            return condition == DataFilter::Contains
                       ? "POSITION(" + text + " IN CAST(" + column + " AS STRING)) > 0"
                       : "STARTS_WITH(CAST(" + column + " AS STRING), " + text + ")";
        }
        if (kind == K::ClickHouse) {
            const auto text = bindParam(args, value.toString(), kind);
            return condition == DataFilter::Contains
                       ? "position(toString(" + column + "), " + text + ") > 0"
                       : "startsWith(toString(" + column + "), " + text + ")";
        }
        if (kind == K::BigQuery || kind == K::Spanner) {
            if (kind == K::Spanner && (!spannerScalarColumn(info) || info.type.startsWith("BYTES", Qt::CaseInsensitive)))
                failEdit(QStringLiteral("请选择可转换为文本的 Spanner 标量字段。"));
            const auto text = bindParam(args, value.toString(), kind);
            const auto expression = "CAST(" + column + " AS STRING)";
            return condition == DataFilter::Contains ? "STRPOS(" + expression + ", " + text + ") > 0"
                                                     : "STARTS_WITH(" + expression + ", " + text + ")";
        }
        if (kind == K::SpannerPostgres || isStreamingSql(kind)) {
            if (kind == K::SpannerPostgres &&
                (!spannerPostgresScalarColumn(info) || info.type.compare("bytea", Qt::CaseInsensitive) == 0))
                failEdit(QStringLiteral("请选择可转换为文本的 Spanner PostgreSQL 字段。"));
            const auto text = bindParam(args, value.toString(), kind);
            return (kind == K::RisingWave ? "POSITION(" + text + " IN CAST(" + column + " AS TEXT))"
                                          : "STRPOS(CAST(" + column + " AS TEXT), " + text + ")") +
                   (condition == DataFilter::Contains ? " > 0" : " = 1");
        }
        if (isInterSystems(kind)) {
            const auto text = bindParam(args, value.toString(), kind);
            return "INSTR(CAST(" + column + " AS VARCHAR(32768)), " + text + ")" +
                   (condition == DataFilter::Contains ? " > 0" : " = 1");
        }
        if (kind == K::Access) {
            const auto text = bindParam(args, value.toString(), kind);
            return "InStr(1, CStr(" + column + "), " + text + ", 1)" +
                   (condition == DataFilter::Contains ? " > 0" : " = 1");
        }
        if (kind == K::QuestDb) {
            const auto text = bindParam(args, value.toString(), kind);
            const auto expression = "CAST(" + column + " AS STRING)";
            return condition == DataFilter::Contains ? "strpos(" + expression + ", " + text + ") > 0"
                                                     : "starts_with(" + expression + ", " + text + ")";
        }
        if (kind == K::IoTDb || kind == K::CnosDb) {
            auto pattern = value.toString().replace("!", "!!").replace("%", "!%").replace("_", "!_");
            if (condition == DataFilter::Contains)
                pattern.prepend('%');
            pattern.append('%');
            return "CAST(" + column + " AS " + (kind == K::CnosDb ? "STRING" : "TEXT") + ") LIKE " +
                   (kind == K::CnosDb ? cnosDbLiteral(pattern) : iotdbLiteral(pattern, "TEXT")) + " ESCAPE '!'";
        }
        if (kind == K::Tdengine) {
            QString pattern = condition == DataFilter::StartsWith ? QStringLiteral("^") : QString{};
            const QString special = QStringLiteral("\\.^$|()[]{}*+?");
            for (const auto ch : value.toString()) {
                if (special.contains(ch))
                    pattern += '\\';
                pattern += ch;
            }
            if (pattern.isEmpty() || pattern == QLatin1String("^"))
                return column + QStringLiteral(" IS NOT NULL");
            return "CAST(" + column + " AS NCHAR(16384)) MATCH " + tdengineLiteral(pattern);
        }
        auto pattern = value.toString();
        pattern.replace("!", "!!").replace("%", "!%").replace("_", "!_");
        if (kind == K::SQLServer)
            pattern.replace("[", "![");
        if (condition == DataFilter::Contains)
            pattern.prepend('%');
        pattern.append('%');
        const QString type = isMySqlFamily(kind) ? "CHAR" : usesOracleSql(kind) ? "VARCHAR2(4000)"
            : kind == K::SQLServer ? "NVARCHAR(MAX)" : kind == K::Firebird ? "VARCHAR(8191)"
            : (kind == K::Db2 || kind == K::Derby) ? "VARCHAR(32672)"
            : (kind == K::Dameng || usesVerifiedJdbcBaseTables(kind)) ? "VARCHAR(4000)"
            : (kind == K::DatabricksSql || usesTranswarpWarehouse(kind) || kind == K::Hive ||
               usesSparkObjectDialect(kind) || kind == K::Impala) ? "STRING"
            : kind == K::SapHana ? "NVARCHAR(5000)" : kind == K::HsqlDb ? "VARCHAR(32768)"
            : (isH2Family(kind) || kind == K::Trino || kind == K::Ignite3 || kind == K::Ignite2) ? "VARCHAR"
                                                                                                 : "TEXT";
        return "CAST(" + column + " AS " + type + ") LIKE " + bindParam(args, pattern, kind) + " ESCAPE '!'";
    }
    default:
        failEdit(QStringLiteral("筛选方式无效"));
    }
    if (kind == K::BigQuery) {
        args << value;
        return column + comparison + bigQueryDataValue(info);
    }
    if (hasOlapWorkbench(kind))
        return column + comparison + olapValue(value, info.type);
    if (kind == K::Databend)
        return column + comparison + databendScalar(value, info.type);
    if (kind == K::Tdengine)
        return column + comparison + tdengineLiteral(value, info.type);
    if (kind == K::IoTDb)
        return column + comparison + iotdbLiteral(value, info.type);
    if (kind == K::CnosDb)
        return column + comparison + cnosDbLiteral(value, info.type);
    return column + comparison + bindTypedColumn(args, value, kind, info);
}

QString keyWhere(const TableDefinition &d, const QVector<QVariant> &original, QVector<QVariant> &args,
                 DatabaseKind k, const QString &rowId) {
    if (primaryKeyColumns(d).isEmpty()) {
        const auto mode = dataEditDialectPolicy(k).noPkRowIdentityMode;
        if (mode == DataRowIdentityMode::InterSystemsId) {
            if (!isValidPhysicalRowIdentity(mode, rowId) ||
                !d.node.tableProperties.value("interSystemsWritable").toBool())
                failEdit(QStringLiteral("缺少可核对的 InterSystems RowID。"));
            return "%ID = " + bindParam(args, rowId, k);
        }
        if (mode == DataRowIdentityMode::OracleRowId) {
            if (!isValidPhysicalRowIdentity(mode, rowId))
                failEdit(QStringLiteral("缺少可核对的 Oracle ROWID。"));
            return "ROWID = CHARTOROWID(" + bindParam(args, rowId, k) + ")";
        }
        if (mode == DataRowIdentityMode::DamengRowId) {
            if (!isValidPhysicalRowIdentity(mode, rowId))
                failEdit(QStringLiteral("缺少可核对的达梦 ROWID。"));
            return "ROWID = " + bindParam(args, rowId.toLongLong(), k);
        }
        if (mode == DataRowIdentityMode::SqliteRowId) {
            if (!isValidPhysicalRowIdentity(mode, rowId))
                failEdit(QStringLiteral("缺少可核对的 SQLite rowid。"));
            return "_rowid_ = " + bindParam(args, rowId.toLongLong(), k);
        }
        if (mode == DataRowIdentityMode::DuckDbRowId) {
            if (!isValidPhysicalRowIdentity(mode, rowId))
                failEdit(QStringLiteral("缺少可核对的 DuckDB rowid。"));
            return "rowid = " + bindParam(args, rowId.toLongLong(), k);
        }
        if (mode == DataRowIdentityMode::PostgresCtid) {
            if (!isValidPhysicalRowIdentity(mode, rowId))
                failEdit(QStringLiteral("缺少可核对的行位置 ctid。"));
            return "ctid = CAST(" + bindParam(args, rowId, k) + " AS tid)";
        }
    }
    if (k == K::Phoenix)
        return phoenixKeyPredicate(d, original);
    if (original.size() != d.columns.size())
        failEdit(QStringLiteral("原始行不完整"));
    QStringList clauses;
    for (auto index : primaryKeyColumns(d)) {
        if (isNullValue(original[index]))
            failEdit(QStringLiteral("主键含 NULL，无法唯一定位记录"));
        clauses << quoteIdentifier(d.columns[index].name, k) + " = " +
                       bindTypedColumn(args, original[index], k, d.columns[index]);
    }
    if (clauses.isEmpty())
        failEdit(QStringLiteral("没有主键，无法写入记录"));
    return clauses.join(" AND ");
}

void driverEditTransaction(Database &db, TransactionAction action, const Cancellation &cancel) {
    const auto result = db.transaction(action, cancel);
    if (result.cancelled)
        failEdit(QStringLiteral("操作已停止"));
    if (!result.error.isEmpty())
        failEdit(result.error);
}

void finishEditTransaction(Database &db, DatabaseKind kind, TransactionAction action,
                           const Cancellation &cancel) {
    if (kind == K::GBase8a)
        checkBoundQuery(db, action == TransactionAction::Commit ? "COMMIT" : "ROLLBACK", {}, cancel);
    else if (hasGaussDatabaseNode(kind))
        gaussTransaction(db, action, cancel);
    else if (dataEditDialectPolicy(kind).usesDriverTransaction)
        driverEditTransaction(db, action, cancel);
    else
        checkBoundQuery(db, action == TransactionAction::Commit ? "COMMIT" : "ROLLBACK", {}, cancel);
}

bool canUseNoPkRowIdentity(DatabaseKind kind, const TableDefinition &schema) {
    const auto mode = dataEditDialectPolicy(kind).noPkRowIdentityMode;
    if (mode == DataRowIdentityMode::None)
        return false;
    if (mode == DataRowIdentityMode::InterSystemsId)
        return schema.node.tableProperties.value("interSystemsWritable").toBool();
    auto hasColumn = [&](const char *name) {
        return std::any_of(schema.columns.cbegin(), schema.columns.cend(), [&](const TableColumn &col) {
            return col.name.compare(QLatin1String(name), Qt::CaseInsensitive) == 0;
        });
    };
    switch (mode) {
    case DataRowIdentityMode::SqliteRowId:
        return !schema.withoutRowid && !hasColumn("_rowid_");
    case DataRowIdentityMode::DuckDbRowId:
        return !hasColumn("rowid");
    case DataRowIdentityMode::PostgresCtid:
        return !hasColumn("ctid");
    case DataRowIdentityMode::OracleRowId:
    case DataRowIdentityMode::DamengRowId:
        return !hasColumn("ROWID");
    default:
        return false;
    }
}

QString noPkRowIdSelectExpr(DataRowIdentityMode mode, DatabaseKind kind, const QString &alias) {
    const QString quotedAlias = quoteIdentifier(alias, kind);
    switch (mode) {
    case DataRowIdentityMode::OracleRowId:
        return QStringLiteral("ROWIDTOCHAR(ROWID) AS ") + quotedAlias;
    case DataRowIdentityMode::DamengRowId:
        return QStringLiteral("CAST(ROWID AS VARCHAR(64)) AS ") + quotedAlias;
    case DataRowIdentityMode::SqliteRowId:
        return QStringLiteral("_rowid_ AS ") + quotedAlias;
    case DataRowIdentityMode::DuckDbRowId:
        return QStringLiteral("rowid AS ") + quotedAlias;
    case DataRowIdentityMode::PostgresCtid:
        return QStringLiteral("ctid::text AS ") + quotedAlias;
    default:
        return {};
    }
}

QString noPkRowIdOrderExpr(DataRowIdentityMode mode, bool descending) {
    const QString dir = descending ? QStringLiteral(" DESC") : QStringLiteral(" ASC");
    switch (mode) {
    case DataRowIdentityMode::OracleRowId:
    case DataRowIdentityMode::DamengRowId:
        return QStringLiteral("ROWID") + dir;
    case DataRowIdentityMode::SqliteRowId:
        return QStringLiteral("_rowid_") + dir;
    case DataRowIdentityMode::DuckDbRowId:
        return QStringLiteral("rowid") + dir;
    case DataRowIdentityMode::PostgresCtid:
        return QStringLiteral("ctid") + dir;
    default:
        return {};
    }
}

QString noPkRowIdReadOnlyError(DataRowIdentityMode mode) {
    switch (mode) {
    case DataRowIdentityMode::OracleRowId:
        return QStringLiteral("Oracle ROWID 缺失或不可用于唯一行定位，当前页仅供查看。");
    case DataRowIdentityMode::DamengRowId:
        return QStringLiteral("达梦 ROWID 缺失或不可用于唯一行定位，当前页仅供查看。");
    case DataRowIdentityMode::SqliteRowId:
        return QStringLiteral("SQLite rowid 缺失或不可用于唯一行定位，当前页仅供查看。");
    case DataRowIdentityMode::DuckDbRowId:
        return QStringLiteral("DuckDB rowid 缺失或不可用于唯一行定位，当前页仅供查看。");
    case DataRowIdentityMode::PostgresCtid:
        return QStringLiteral("行位置 ctid 缺失或不可用于唯一行定位，当前页仅供查看。");
    default:
        return QStringLiteral("RowID 缺失或重复，当前页仅供查看。");
    }
}

} // namespace data_edit_detail

bool supportsDataEditing(DatabaseKind kind) {
    return dataEditDialectPolicy(kind).supportsDirectTableEditing;
}

bool supportsDataBrowsing(DatabaseKind kind) {
    return dataEditDialectPolicy(kind).supportsTableBrowsing;
}

DataRowIdentityMode dataEditNoPkRowIdentityMode(DatabaseKind kind) {
    return dataEditDialectPolicy(kind).noPkRowIdentityMode;
}

bool supportsDataEditDefaultOnUpdate(DatabaseKind kind) {
    return dataEditDialectPolicy(kind).supportsDefaultOnUpdate;
}

bool isValidPhysicalRowIdentity(DataRowIdentityMode mode, const QString &rowId) {
    switch (mode) {
    case DataRowIdentityMode::OracleRowId:
        return isValidOracleRowId(rowId);
    case DataRowIdentityMode::DamengRowId:
    case DataRowIdentityMode::SqliteRowId: {
        if (rowId.isEmpty())
            return false;
        bool ok = false;
        const qint64 value = rowId.toLongLong(&ok);
        return ok && QString::number(value) == rowId;
    }
    case DataRowIdentityMode::DuckDbRowId: {
        if (rowId.isEmpty())
            return false;
        bool ok = false;
        const qint64 value = rowId.toLongLong(&ok);
        return ok && value >= 0 && QString::number(value) == rowId;
    }
    case DataRowIdentityMode::PostgresCtid: {
        static const QRegularExpression ctidRe(QStringLiteral(R"(\A\([0-9]{1,10},[0-9]{1,6}\)\z)"));
        return ctidRe.match(rowId).hasMatch();
    }
    case DataRowIdentityMode::InterSystemsId:
        return !rowId.isEmpty() && rowId.size() <= 1024 && !rowId.contains(QChar::Null);
    case DataRowIdentityMode::None:
        return false;
    }
    return false;
}

QString bindDataColumn(QVector<QVariant> &bindings, const QVariant &value, DatabaseKind driver,
                       const TableColumn &column) {
    return data_edit_detail::bindTypedColumn(bindings, value, driver, column);
}

} // namespace quesail
