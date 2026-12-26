// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/column_type_spec.hpp"

#include "quesail/sql/compiler/mysql_numeric.hpp"

#include <QRegularExpression>
#include <QSet>

namespace quesail {
namespace {

using K = DatabaseKind;

bool isMySqlDimensionFamily(K kind) {
    return isMySqlFamily(kind) || kind == K::GBase8a || kind == K::SingleStore;
}

bool isPostgresDimensionFamily(K kind) {
    return usesPostgresCompatibleSql(kind) || kind == K::PolarDbPostgres ||
           kind == K::TimescaleDb || kind == K::Doltgres || kind == K::Cloudberry ||
           kind == K::OpenTenBase || kind == K::GBase8c || kind == K::HighGo ||
           kind == K::Vastbase || kind == K::IvorySql || kind == K::UxDb ||
           kind == K::Kingbase || kind == K::OpenGauss || kind == K::GaussDb ||
           kind == K::MogDb || kind == K::SpannerPostgres || kind == K::Redshift ||
           kind == K::Hologres || kind == K::RisingWave || kind == K::Materialize ||
           kind == K::KwDb;
}

bool isOracleDimensionFamily(K kind) {
    return usesOracleSql(kind) || kind == K::Dameng || kind == K::YashanDb ||
           kind == K::Oscar || kind == K::SunDb;
}

bool isInformixDimensionFamily(K kind) {
    return kind == K::Informix || kind == K::GBase8s;
}

bool isSqliteDimensionFamily(K kind) {
    return kind == K::SQLite || usesRemoteSqliteDialect(kind);
}

bool temporalDoesNotSupportFractionalPrecision(K kind) {
    return kind == K::Firebird || isSqliteDimensionFamily(kind) || kind == K::Access ||
           kind == K::DuckDb || kind == K::BigQuery || kind == K::Spanner ||
           kind == K::Tdengine || kind == K::QuestDb || kind == K::Derby ||
           kind == K::IoTDb || kind == K::CnosDb || kind == K::ManticoreSearch;
}

bool supportsStandardFloatPrecision(K kind) {
    return isPostgresDimensionFamily(kind) || isOracleDimensionFamily(kind) ||
           kind == K::SQLServer || kind == K::Db2 || kind == K::SapHana ||
           kind == K::Teradata || isInformixDimensionFamily(kind) || isH2Family(kind) ||
           kind == K::HsqlDb || kind == K::Derby || kind == K::Snowflake;
}

bool binaryTypeHasNoLength(K kind) {
    return kind == K::Hive || kind == K::SparkSql || kind == K::DatabricksSql ||
           kind == K::Kyuubi || kind == K::Impala || kind == K::Databend ||
           kind == K::QuestDb || kind == K::BigQuery;
}

QString extractLeadingTypeKey(const QString &type, QString *trailingOut = nullptr,
                              int *headEndOut = nullptr) {
    const QString trimmed = type.trimmed();
    // Match multi-word SQL type names cleanly first.
    static const QRegularExpression kMultiWordRe(
        QStringLiteral(R"re(^(NATIONAL\s+CHARACTER\s+VARYING|NATIONAL\s+CHAR\s+VARYING|NATIONAL\s+CHARACTER|NATIONAL\s+CHAR|CHARACTER\s+VARYING|CHAR\s+VARYING|BIT\s+VARYING|DOUBLE\s+PRECISION|LONG\s+RAW|TIME\s+WITH\s+TIME\s+ZONE|TIME\s+WITHOUT\s+TIME\s+ZONE|TIMESTAMP\s+WITH\s+TIME\s+ZONE|TIMESTAMP\s+WITHOUT\s+TIME\s+ZONE|TIMESTAMP\s+WITH\s+LOCAL\s+TIME\s+ZONE|BINARY_FLOAT|BINARY_DOUBLE|[A-Za-z_][A-Za-z0-9_]*)\b)re"),
        QRegularExpression::CaseInsensitiveOption);
    const QRegularExpressionMatch m = kMultiWordRe.match(trimmed);
    if (!m.hasMatch()) {
        if (trailingOut) trailingOut->clear();
        if (headEndOut) *headEndOut = 0;
        return {};
    }
    const QString key = m.captured(1).simplified().toUpper();
    if (trailingOut) *trailingOut = trimmed.mid(m.capturedEnd());
    if (headEndOut) *headEndOut = m.capturedEnd();
    return key;
}

QString baseTemporalKey(const QString &key) {
    if (key.startsWith(QLatin1String("TIMESTAMP "))) return QStringLiteral("TIMESTAMP");
    if (key.startsWith(QLatin1String("TIME "))) return QStringLiteral("TIME");
    return key;
}

bool isWrapperOrParameterizedCustomType(const QString &upperKey) {
    static const QSet<QString> kWrappers{
        QStringLiteral("NULLABLE"), QStringLiteral("LOWCARDINALITY"),
        QStringLiteral("ARRAY"), QStringLiteral("MAP"), QStringLiteral("TUPLE"),
        QStringLiteral("STRUCT"), QStringLiteral("NESTED"),
        QStringLiteral("FIXEDSTRING"), QStringLiteral("DATETIME64"),
        QStringLiteral("DECIMAL32"), QStringLiteral("DECIMAL64"),
        QStringLiteral("DECIMAL128"), QStringLiteral("DECIMAL256"),
        QStringLiteral("GEOHASH"), QStringLiteral("PERIOD"),
        QStringLiteral("LIST"), QStringLiteral("SET"), QStringLiteral("FROZEN"),
        QStringLiteral("SIMPLEAGGREGATEFUNCTION"), QStringLiteral("AGGREGATEFUNCTION"),
    };
    return kWrappers.contains(upperKey);
}

bool isCompoundOrWrapperType(const QString &trimmed) {
    if (trimmed.contains(QLatin1Char('<'))) return true;
    const QString key = extractLeadingTypeKey(trimmed);
    return !key.isEmpty() && isWrapperOrParameterizedCustomType(key);
}

QString repairMisplacedMySqlDim(const QString &type) {
    // A saved draft or an edit in the separate length cell may have appended
    // (M[,D]) to UNSIGNED or ZEROFILL. Preserve original spelling and spacing.
    static const QRegularExpression kMisplaced(
        QStringLiteral(R"re(^([a-z][a-z0-9]*(?:\s+precision)?)(\s+(?:unsigned(?:\s+zerofill)?|zerofill))\s*(\(\s*[0-9]+(?:\s*,\s*[0-9]+)?\s*\))$)re"),
        QRegularExpression::CaseInsensitiveOption);
    const QRegularExpressionMatch match = kMisplaced.match(type);
    if (!match.hasMatch()) return type;
    const std::string spelling = match.captured(1).simplified().toUpper().toStdString();
    if (!sql::compiler::mysqlNumericColumn(spelling)) return type;
    return match.captured(1) + match.captured(3) + match.captured(2);
}

} // namespace

bool columnTypeHasChoiceMembers(const QString &type) {
    static const QRegularExpression kChoice(
        QStringLiteral(R"re(^\s*(?:ENUM|SET)\s*\()re"),
        QRegularExpression::CaseInsensitiveOption);
    return kChoice.match(type).hasMatch();
}

ColumnDimensionParts extractColumnTypeDimensions(const QString &type) {
    ColumnDimensionParts parts;
    const QString trimmed = type.trimmed();
    if (columnTypeHasChoiceMembers(trimmed) || isCompoundOrWrapperType(trimmed)) return parts;
    static const QRegularExpression kDimRe(
        QStringLiteral(R"re(\(\s*([0-9]+[KMG]?|MAX)(?:\s*,\s*([0-9]+))?(?:\s+(CHAR|BYTE))?\s*\))re"),
        QRegularExpression::CaseInsensitiveOption);
    const QRegularExpressionMatch match = kDimRe.match(type);
    if (!match.hasMatch()) return parts;
    parts.hasDimensions = true;
    parts.length = match.captured(1).toUpper();
    parts.scale = match.captured(2);
    parts.unit = match.captured(3).toUpper();
    parts.start = match.capturedStart();
    parts.lengthSpan = match.capturedLength();
    return parts;
}

QString columnTypeDisplayBase(const QString &type) {
    const ColumnDimensionParts parts = extractColumnTypeDimensions(type);
    if (!parts.hasDimensions) return type;
    QString base = type;
    base.remove(parts.start, parts.lengthSpan);
    return base;
}

ColumnTypeDimensionSpec columnTypeDimensionSpec(DatabaseKind kind, const QString &type) {
    ColumnTypeDimensionSpec spec;
    const QString trimmed = type.trimmed();
    if (trimmed.isEmpty()) return spec;

    if (columnTypeHasChoiceMembers(trimmed)) {
        spec.kind = ColumnDimensionKind::ChoiceMembers;
        spec.isChoiceMembers = true;
        spec.isKnownBuiltin = true;
        return spec;
    }

    if (isCompoundOrWrapperType(trimmed)) {
        spec.kind = ColumnDimensionKind::None;
        spec.allowsLength = false;
        spec.allowsScale = false;
        spec.isKnownBuiltin = false;
        return spec;
    }

    const QString rawKey = extractLeadingTypeKey(trimmed);
    if (rawKey.isEmpty()) {
        spec.kind = ColumnDimensionKind::LengthOnly;
        spec.allowsLength = true;
        return spec;
    }

    // CQL (Cassandra / ScyllaDB) does not accept parenthesized dimensions on scalar types.
    if (isCqlFamily(kind)) {
        spec.kind = ColumnDimensionKind::None;
        spec.isKnownBuiltin = true;
        return spec;
    }

    const QString key = baseTemporalKey(rawKey);
    const bool mysqlFam = isMySqlDimensionFamily(kind);
    const bool pgFam = isPostgresDimensionFamily(kind);
    const bool oraFam = isOracleDimensionFamily(kind);
    const bool infFam = isInformixDimensionFamily(kind);
    const bool isMssql = (kind == K::SQLServer);
    const bool isSpannerKind = (kind == K::Spanner);
    const bool isBigQuery = (kind == K::BigQuery);
    const bool isDb2 = (kind == K::Db2);
    const bool isHana = (kind == K::SapHana);

    // QuestDB only accepts (precision, scale) on DECIMAL/DEC/NUMERIC; all other
    // non-compound types (including VARCHAR, BINARY, SYMBOL, TIMESTAMP) take no length.
    if (kind == K::QuestDb) {
        if (key == QLatin1String("DECIMAL") || key == QLatin1String("DEC") ||
            key == QLatin1String("NUMERIC")) {
            spec.kind = ColumnDimensionKind::PrecisionOptionalScale;
            spec.allowsLength = true;
            spec.allowsScale = true;
            spec.isKnownBuiltin = true;
            return spec;
        }
        spec.kind = ColumnDimensionKind::None;
        spec.isKnownBuiltin = true;
        return spec;
    }

    // Precision + optional scale types.
    static const QSet<QString> kPrecisionTypes{
        QStringLiteral("DECIMAL"), QStringLiteral("DEC"), QStringLiteral("NUMERIC"),
        QStringLiteral("NUMBER"), QStringLiteral("FIXED"), QStringLiteral("BIGNUMERIC"),
        QStringLiteral("DECIMALV2"), QStringLiteral("DECIMALV3"),
    };
    static const QSet<QString> kMySqlFloatTypes{
        QStringLiteral("FLOAT"), QStringLiteral("FLOAT4"), QStringLiteral("FLOAT8"),
        QStringLiteral("DOUBLE"), QStringLiteral("REAL"),
    };
    if (kPrecisionTypes.contains(key) ||
        (mysqlFam && kMySqlFloatTypes.contains(key)) ||
        (infFam && key == QLatin1String("MONEY"))) {
        spec.kind = ColumnDimensionKind::PrecisionOptionalScale;
        spec.allowsLength = true;
        spec.allowsScale = true;
        spec.isKnownBuiltin = true;
        return spec;
    }

    // String / binary types supporting MAX.
    if ((isMssql && (key == QLatin1String("VARCHAR") || key == QLatin1String("NVARCHAR") ||
                     key == QLatin1String("VARBINARY"))) ||
        (isSpannerKind && (key == QLatin1String("STRING") || key == QLatin1String("BYTES")))) {
        spec.kind = ColumnDimensionKind::LengthOrMax;
        spec.allowsLength = true;
        spec.allowsMax = true;
        spec.isKnownBuiltin = true;
        return spec;
    }

    // Db2 LOB types accept optional K/M/G size units (e.g. CLOB(1M)).
    if (isDb2 && (key == QLatin1String("CLOB") || key == QLatin1String("BLOB") ||
                  key == QLatin1String("DBCLOB") || key == QLatin1String("NCLOB"))) {
        spec.kind = ColumnDimensionKind::LengthOnly;
        spec.allowsLength = true;
        spec.allowsSizeUnit = true;
        spec.isKnownBuiltin = true;
        return spec;
    }

    // Standard single-length types.
    static const QSet<QString> kLengthOnlyTypes{
        QStringLiteral("CHAR"), QStringLiteral("CHARACTER"),
        QStringLiteral("NCHAR"), QStringLiteral("NATIONAL CHAR"),
        QStringLiteral("NATIONAL CHARACTER"), QStringLiteral("VARCHAR"),
        QStringLiteral("NVARCHAR"), QStringLiteral("VARCHAR2"),
        QStringLiteral("NVARCHAR2"), QStringLiteral("CHAR VARYING"),
        QStringLiteral("CHARACTER VARYING"), QStringLiteral("NATIONAL CHAR VARYING"),
        QStringLiteral("NATIONAL CHARACTER VARYING"), QStringLiteral("BINARY"),
        QStringLiteral("VARBINARY"), QStringLiteral("RAW"),
        QStringLiteral("VARBYTE"), QStringLiteral("LVARCHAR"),
        QStringLiteral("DECFLOAT"), QStringLiteral("BIT VARYING"),
        QStringLiteral("BPCHAR"),
    };
    const bool binaryWithoutLength = (key == QLatin1String("BINARY") && binaryTypeHasNoLength(kind));
    if ((!binaryWithoutLength && kLengthOnlyTypes.contains(key)) ||
        (kind == K::Access && key == QLatin1String("TEXT")) ||
        (isBigQuery && (key == QLatin1String("STRING") || key == QLatin1String("BYTES"))) ||
        (isDb2 && (key == QLatin1String("GRAPHIC") || key == QLatin1String("VARGRAPHIC"))) ||
        (isHana && (key == QLatin1String("ALPHANUM") || key == QLatin1String("SHORTTEXT"))) ||
        (kind == K::Teradata && key == QLatin1String("BYTE")) ||
        (kind == K::Tdengine && key == QLatin1String("GEOMETRY")) ||
        ((mysqlFam || pgFam) && key == QLatin1String("BIT")) ||
        (oraFam && key == QLatin1String("UROWID")) ||
        (supportsStandardFloatPrecision(kind) && key == QLatin1String("FLOAT"))) {
        spec.kind = ColumnDimensionKind::LengthOnly;
        spec.allowsLength = true;
        spec.isKnownBuiltin = true;
        return spec;
    }

    // MySQL legacy integer display width (e.g. INT(11), BIGINT(20)) and YEAR(4).
    static const QSet<QString> kMySqlIntTypes{
        QStringLiteral("TINYINT"), QStringLiteral("SMALLINT"), QStringLiteral("MEDIUMINT"),
        QStringLiteral("INT"), QStringLiteral("INTEGER"), QStringLiteral("BIGINT"),
        QStringLiteral("INT1"), QStringLiteral("INT2"), QStringLiteral("INT3"),
        QStringLiteral("INT4"), QStringLiteral("INT8"),
    };
    if (mysqlFam && (kMySqlIntTypes.contains(key) || key == QLatin1String("YEAR"))) {
        spec.kind = ColumnDimensionKind::LegacyDisplayWidth;
        spec.allowsLength = true;
        spec.isKnownBuiltin = true;
        return spec;
    }

    // Fractional-second temporal types.
    static const QSet<QString> kTemporalWithFrac{
        QStringLiteral("TIME"), QStringLiteral("TIMETZ"),
        QStringLiteral("TIMESTAMP"), QStringLiteral("TIMESTAMPTZ"),
        QStringLiteral("DATETIME"), QStringLiteral("DATETIME2"),
        QStringLiteral("DATETIMEOFFSET"), QStringLiteral("INTERVAL"),
    };
    if (kTemporalWithFrac.contains(key)) {
        if ((key == QLatin1String("DATETIME") && (isMssql || kind == K::ClickHouse)) ||
            (key == QLatin1String("TIMESTAMP") && kind == K::ClickHouse) ||
            temporalDoesNotSupportFractionalPrecision(kind)) {
            spec.kind = ColumnDimensionKind::None;
            spec.isKnownBuiltin = true;
            return spec;
        }
        spec.kind = ColumnDimensionKind::FractionalSeconds;
        spec.allowsLength = true;
        spec.isKnownBuiltin = true;
        return spec;
    }

    // Fixed-width scalar / LOB / non-parameterized built-in types.
    static const QSet<QString> kFixedScalars{
        QStringLiteral("TINYINT"), QStringLiteral("SMALLINT"), QStringLiteral("MEDIUMINT"),
        QStringLiteral("INT"), QStringLiteral("INTEGER"), QStringLiteral("BIGINT"),
        QStringLiteral("INT1"), QStringLiteral("INT2"), QStringLiteral("INT3"),
        QStringLiteral("INT4"), QStringLiteral("INT8"), QStringLiteral("INT16"),
        QStringLiteral("INT32"), QStringLiteral("INT64"), QStringLiteral("INT128"),
        QStringLiteral("INT256"), QStringLiteral("HUGEINT"), QStringLiteral("LARGEINT"),
        QStringLiteral("BYTEINT"), QStringLiteral("UINT8"), QStringLiteral("UINT16"),
        QStringLiteral("UINT32"), QStringLiteral("UINT64"), QStringLiteral("UINT128"),
        QStringLiteral("UINT256"), QStringLiteral("UTINYINT"), QStringLiteral("USMALLINT"),
        QStringLiteral("UINTEGER"), QStringLiteral("UBIGINT"), QStringLiteral("UHUGEINT"),
        QStringLiteral("LONG"), QStringLiteral("LONG RAW"), QStringLiteral("SHORT"),
        QStringLiteral("BYTE"), QStringLiteral("COUNTER"), QStringLiteral("SERIAL"),
        QStringLiteral("SMALLSERIAL"), QStringLiteral("BIGSERIAL"), QStringLiteral("SERIAL8"),
        QStringLiteral("VARINT"), QStringLiteral("BOOLEAN"), QStringLiteral("BOOL"),
        QStringLiteral("YESNO"), QStringLiteral("BIT"), QStringLiteral("BITSTRING"),
        QStringLiteral("STRING"), QStringLiteral("BYTES"), QStringLiteral("BINARY"),
        QStringLiteral("ASCII"), QStringLiteral("DATE"), QStringLiteral("DATE32"),
        QStringLiteral("SMALLDATETIME"), QStringLiteral("SECONDDATE"),
        QStringLiteral("TIMESTAMP_S"), QStringLiteral("TIMESTAMP_MS"),
        QStringLiteral("TIMESTAMP_NS"), QStringLiteral("DURATION"),
        QStringLiteral("YEAR"), QStringLiteral("UUID"), QStringLiteral("TIMEUUID"),
        QStringLiteral("UNIQUEIDENTIFIER"), QStringLiteral("GUID"),
        QStringLiteral("TEXT"), QStringLiteral("TINYTEXT"), QStringLiteral("MEDIUMTEXT"),
        QStringLiteral("LONGTEXT"), QStringLiteral("NTEXT"), QStringLiteral("MEMO"),
        QStringLiteral("CLOB"), QStringLiteral("NCLOB"),
        QStringLiteral("BLOB"), QStringLiteral("TINYBLOB"), QStringLiteral("MEDIUMBLOB"),
        QStringLiteral("LONGBLOB"), QStringLiteral("BYTEA"), QStringLiteral("OLE"),
        QStringLiteral("JSON"), QStringLiteral("JSONB"), QStringLiteral("XML"),
        QStringLiteral("IMAGE"), QStringLiteral("VARIANT"), QStringLiteral("OBJECT"),
        QStringLiteral("SUPER"), QStringLiteral("HLL"), QStringLiteral("HLLSKETCH"),
        QStringLiteral("BITMAP"), QStringLiteral("QUANTILE_STATE"),
        QStringLiteral("DOUBLE"), QStringLiteral("DOUBLE PRECISION"),
        QStringLiteral("FLOAT"), QStringLiteral("FLOAT4"), QStringLiteral("FLOAT8"),
        QStringLiteral("FLOAT32"), QStringLiteral("FLOAT64"), QStringLiteral("REAL"),
        QStringLiteral("BINARY_FLOAT"), QStringLiteral("BINARY_DOUBLE"),
        QStringLiteral("SINGLE"), QStringLiteral("SMALLDECIMAL"),
        QStringLiteral("CURRENCY"), QStringLiteral("MONEY"), QStringLiteral("SMALLMONEY"),
        QStringLiteral("ROWID"), QStringLiteral("UROWID"), QStringLiteral("ROWVERSION"),
        QStringLiteral("SQL_VARIANT"), QStringLiteral("HIERARCHYID"),
        QStringLiteral("GEOGRAPHY"), QStringLiteral("GEOMETRY"),
        QStringLiteral("ST_GEOMETRY"), QStringLiteral("ST_POINT"),
        QStringLiteral("INET"), QStringLiteral("CIDR"), QStringLiteral("MACADDR"),
        QStringLiteral("IPV4"), QStringLiteral("IPV6"), QStringLiteral("LONG256"),
        QStringLiteral("SYMBOL"), QStringLiteral("MULTI"), QStringLiteral("MULTI64"),
    };
    if (kFixedScalars.contains(key)) {
        spec.kind = ColumnDimensionKind::None;
        spec.isKnownBuiltin = true;
        return spec;
    }

    // Unknown / user-defined types (domains, ClickHouse custom types, etc.).
    spec.kind = ColumnDimensionKind::LengthOnly;
    spec.allowsLength = true;
    spec.isKnownBuiltin = false;
    return spec;
}

bool columnTypeSupportsLength(DatabaseKind kind, const QString &type) {
    return columnTypeDimensionSpec(kind, type).allowsLength;
}

bool columnTypeSupportsScale(DatabaseKind kind, const QString &type) {
    return columnTypeDimensionSpec(kind, type).allowsScale;
}

bool columnTypeAllowsMaxLength(DatabaseKind kind, const QString &type) {
    return columnTypeDimensionSpec(kind, type).allowsMax;
}

QString normalizeMySqlColumnDimensions(const QString &type) {
    return repairMisplacedMySqlDim(type);
}

QString normalizeColumnTypeDimensions(DatabaseKind kind, const QString &type) {
    QString trimmed = type.trimmed();
    if (trimmed.isEmpty()) return trimmed;

    if (isMySqlDimensionFamily(kind)) {
        trimmed = repairMisplacedMySqlDim(trimmed);
    }

    const ColumnTypeDimensionSpec spec = columnTypeDimensionSpec(kind, trimmed);
    if (spec.isChoiceMembers || !spec.isKnownBuiltin) {
        return trimmed;
    }

    if (spec.kind == ColumnDimensionKind::None) {
        // Strip accidental (N), (N, M), (NK/M/G), (N CHAR/BYTE), or (MAX) right after
        // a fixed-width scalar type while preserving trailing clauses (e.g. WITH TIME ZONE,
        // SUB_TYPE TEXT, []) and non-numeric args (e.g. ClickHouse DateTime('UTC')).
        QString trailing;
        int headEnd = 0;
        const QString key = extractLeadingTypeKey(trimmed, &trailing, &headEnd);
        if (key.isEmpty() || headEnd <= 0 || headEnd > int(trimmed.size())) return trimmed;
        static const QRegularExpression kLeadingDimRe(
            QStringLiteral(R"re(^\s*\(\s*(?:[0-9]+[KMG]?|MAX)(?:\s*,\s*[0-9]+)?(?:\s+(?:CHAR|BYTE))?\s*\)(.*)$)re"),
            QRegularExpression::CaseInsensitiveOption);
        const QRegularExpressionMatch dimMatch = kLeadingDimRe.match(trailing);
        if (!dimMatch.hasMatch()) return trimmed;
        const QString head = trimmed.left(headEnd);
        const QString rest = dimMatch.captured(1).trimmed();
        if (rest.isEmpty()) return head;
        if (rest.startsWith(QLatin1Char('['))) return head + rest;
        return head + QLatin1Char(' ') + rest;
    }

    return trimmed;
}

QString applyColumnTypeDimensionEdit(DatabaseKind kind,
                                     const QString &currentType,
                                     const QString &newLength,
                                     const QString &newScale,
                                     bool editingScale,
                                     bool *accepted) {
    if (accepted) *accepted = false;
    const ColumnTypeDimensionSpec spec = columnTypeDimensionSpec(kind, currentType);
    if (spec.isChoiceMembers || !spec.allowsLength) return currentType;
    if (editingScale && !spec.allowsScale) return currentType;

    static const QRegularExpression kValidLength(QStringLiteral(R"(^(?:[1-9][0-9]*|0|MAX)$)"));
    static const QRegularExpression kValidLengthWithUnit(QStringLiteral(R"(^(?:[1-9][0-9]*[KMG]?|0|MAX)$)"));
    static const QRegularExpression kValidScale(QStringLiteral(R"(^[0-9]+$)"));

    const ColumnDimensionParts existing = extractColumnTypeDimensions(currentType);
    const QString length = editingScale ? existing.length : newLength.trimmed().toUpper();
    const QString scale = spec.allowsScale ? (editingScale ? newScale.trimmed() : existing.scale) : QString{};

    const QRegularExpression &lengthRe = spec.allowsSizeUnit ? kValidLengthWithUnit : kValidLength;
    if (!length.isEmpty() && !lengthRe.match(length).hasMatch()) return currentType;
    if (length == QLatin1String("0") && spec.kind != ColumnDimensionKind::FractionalSeconds) return currentType;
    if (!scale.isEmpty() && !kValidScale.match(scale).hasMatch()) return currentType;
    if (length == QLatin1String("MAX") && !spec.allowsMax) return currentType;
    if (editingScale && length.isEmpty() && !scale.isEmpty()) return currentType;

    const QString unitSuffix = (!existing.unit.isEmpty() && !length.isEmpty() &&
                                length != QLatin1String("MAX") && scale.isEmpty())
                                   ? (QLatin1Char(' ') + existing.unit)
                                   : QString{};
    const QString suffix = length.isEmpty()
                               ? QString{}
                               : (QLatin1Char('(') + length +
                                  (scale.isEmpty() ? QString{} : (QLatin1Char(',') + scale)) +
                                  unitSuffix + QLatin1Char(')'));
    QString updated = currentType;
    if (existing.hasDimensions) {
        updated.replace(existing.start, existing.lengthSpan, suffix);
    } else if (!suffix.isEmpty()) {
        // Insert right after the leading type keyword so trailing modifiers (e.g.
        // WITH TIME ZONE, UNSIGNED, BYTE/CHAR, []) stay in valid SQL order.
        static const QRegularExpression kTemporalHeadRe(
            QStringLiteral(R"re(^(TIMESTAMP|TIME)\s+(?:WITH|WITHOUT)\s+)re"),
            QRegularExpression::CaseInsensitiveOption);
        const QRegularExpressionMatch tm = kTemporalHeadRe.match(updated);
        if (tm.hasMatch()) {
            updated.insert(tm.capturedEnd(1), suffix);
        } else {
            int headEnd = 0;
            const QString key = extractLeadingTypeKey(updated, nullptr, &headEnd);
            if (!key.isEmpty() && headEnd > 0 && headEnd <= int(updated.size())) {
                updated.insert(headEnd, suffix);
            } else {
                updated += suffix;
            }
        }
    }
    updated = normalizeColumnTypeDimensions(kind, updated);
    if (accepted) *accepted = true;
    return updated;
}

QString defaultColumnType(DatabaseKind kind) {
    using K = DatabaseKind;
    if (kind == K::Spanner) return QStringLiteral("STRING(MAX)");
    if (kind == K::ClickHouse) return QStringLiteral("String");
    if (kind == K::BigQuery || kind == K::IoTDb || kind == K::CnosDb || kind == K::Databend ||
        kind == K::Hive || kind == K::SparkSql || kind == K::DatabricksSql ||
        kind == K::Kyuubi || kind == K::Impala || usesTranswarpWarehouse(kind)) {
        return QStringLiteral("STRING");
    }
    if (kind == K::Access) return QStringLiteral("TEXT(255)");
    if (kind == K::QuestDb || kind == K::DuckDb) return QStringLiteral("VARCHAR");
    if (usesOracleSql(kind) || kind == K::YashanDb) return QStringLiteral("VARCHAR2(255)");
    if (kind == K::SQLServer || kind == K::SapHana) return QStringLiteral("NVARCHAR(255)");
    if (isSqliteDimensionFamily(kind) || kind == K::ManticoreSearch) return QStringLiteral("TEXT");
    if (isCqlFamily(kind)) return QStringLiteral("text");
    if (kind == K::SpannerPostgres || isStreamingSql(kind) || usesNativePostgres(kind)) {
        return QStringLiteral("varchar(255)");
    }
    return QStringLiteral("VARCHAR(255)");
}

QStringList commonColumnTypes(DatabaseKind kind) {
    using K = DatabaseKind;
    QStringList options;
    if (isSqliteDimensionFamily(kind)) {
        options = QStringList{
            QStringLiteral("INTEGER"), QStringLiteral("TEXT"), QStringLiteral("REAL"),
            QStringLiteral("BLOB"), QStringLiteral("NUMERIC"),
        };
    } else if (kind == K::DuckDb) {
        options = QStringList{
            QStringLiteral("INTEGER"), QStringLiteral("BIGINT"), QStringLiteral("SMALLINT"),
            QStringLiteral("TINYINT"), QStringLiteral("UBIGINT"), QStringLiteral("HUGEINT"),
            QStringLiteral("VARCHAR"), QStringLiteral("BOOLEAN"), QStringLiteral("DECIMAL(18,2)"),
            QStringLiteral("DOUBLE"), QStringLiteral("FLOAT"), QStringLiteral("DATE"),
            QStringLiteral("TIME"), QStringLiteral("TIMESTAMP"), QStringLiteral("TIMESTAMPTZ"),
            QStringLiteral("UUID"), QStringLiteral("BLOB"), QStringLiteral("JSON"),
        };
    } else if (isCqlFamily(kind)) {
        options = QStringList{
            QStringLiteral("text"), QStringLiteral("varchar"), QStringLiteral("ascii"),
            QStringLiteral("int"), QStringLiteral("bigint"), QStringLiteral("smallint"),
            QStringLiteral("tinyint"), QStringLiteral("varint"), QStringLiteral("decimal"),
            QStringLiteral("double"), QStringLiteral("float"), QStringLiteral("boolean"),
            QStringLiteral("uuid"), QStringLiteral("timeuuid"), QStringLiteral("date"),
            QStringLiteral("time"), QStringLiteral("timestamp"), QStringLiteral("duration"),
            QStringLiteral("blob"), QStringLiteral("inet"), QStringLiteral("counter"),
        };
    } else if (kind == K::CnosDb) {
        options = QStringList{
            QStringLiteral("BIGINT"), QStringLiteral("BIGINT UNSIGNED"), QStringLiteral("DOUBLE"),
            QStringLiteral("STRING"), QStringLiteral("BOOLEAN"),
        };
    } else if (kind == K::IoTDb) {
        options = QStringList{
            QStringLiteral("TIMESTAMP"), QStringLiteral("STRING"), QStringLiteral("TEXT"),
            QStringLiteral("BOOLEAN"), QStringLiteral("INT32"), QStringLiteral("INT64"),
            QStringLiteral("FLOAT"), QStringLiteral("DOUBLE"), QStringLiteral("DATE"),
            QStringLiteral("BLOB"), QStringLiteral("OBJECT"),
        };
    } else if (kind == K::Tdengine) {
        options = QStringList{
            QStringLiteral("TIMESTAMP"), QStringLiteral("BOOL"), QStringLiteral("TINYINT"),
            QStringLiteral("SMALLINT"), QStringLiteral("INT"), QStringLiteral("BIGINT"),
            QStringLiteral("BIGINT UNSIGNED"), QStringLiteral("FLOAT"), QStringLiteral("DOUBLE"),
            QStringLiteral("VARCHAR(255)"), QStringLiteral("NCHAR(64)"),
            QStringLiteral("VARBINARY(255)"), QStringLiteral("DECIMAL(18, 4)"),
            QStringLiteral("JSON"),
        };
    } else if (kind == K::QuestDb) {
        options = QStringList{
            QStringLiteral("TIMESTAMP"), QStringLiteral("TIMESTAMP_NS"), QStringLiteral("SYMBOL"),
            QStringLiteral("VARCHAR"), QStringLiteral("STRING"), QStringLiteral("INT"),
            QStringLiteral("LONG"), QStringLiteral("DOUBLE"), QStringLiteral("FLOAT"),
            QStringLiteral("BOOLEAN"), QStringLiteral("DATE"), QStringLiteral("UUID"),
            QStringLiteral("IPV4"), QStringLiteral("LONG256"), QStringLiteral("BINARY"),
            QStringLiteral("GEOHASH(8C)"), QStringLiteral("DECIMAL(18,2)"),
        };
    } else if (kind == K::Access) {
        options = QStringList{
            QStringLiteral("TEXT(255)"), QStringLiteral("MEMO"), QStringLiteral("LONG"),
            QStringLiteral("SHORT"), QStringLiteral("BYTE"), QStringLiteral("COUNTER"),
            QStringLiteral("YESNO"), QStringLiteral("CURRENCY"), QStringLiteral("DECIMAL(18,2)"),
            QStringLiteral("SINGLE"), QStringLiteral("DOUBLE"), QStringLiteral("DATETIME"),
            QStringLiteral("GUID"), QStringLiteral("OLE"),
        };
    } else if (isAnalyticalMySql(kind)) {
        options = QStringList{
            QStringLiteral("BIGINT"), QStringLiteral("INT"), QStringLiteral("LARGEINT"),
            QStringLiteral("VARCHAR(255)"), QStringLiteral("STRING"), QStringLiteral("BOOLEAN"),
            QStringLiteral("DOUBLE"), QStringLiteral("DECIMAL(18,2)"), QStringLiteral("DATE"),
            QStringLiteral("DATETIME"),
        };
    } else if (kind == K::Databend) {
        options = QStringList{
            QStringLiteral("BIGINT"), QStringLiteral("STRING"), QStringLiteral("INT"),
            QStringLiteral("BOOLEAN"), QStringLiteral("DOUBLE"), QStringLiteral("DECIMAL(18,2)"),
            QStringLiteral("DATE"), QStringLiteral("TIMESTAMP"), QStringLiteral("VARIANT"),
            QStringLiteral("BINARY"),
        };
    } else if (kind == K::ClickHouse) {
        options = QStringList{
            QStringLiteral("UInt64"), QStringLiteral("Int64"), QStringLiteral("String"),
            QStringLiteral("Float64"), QStringLiteral("Date"), QStringLiteral("DateTime"),
            QStringLiteral("Bool"), QStringLiteral("UUID"), QStringLiteral("Decimal(18,2)"),
            QStringLiteral("Array(String)"),
        };
    } else if (kind == K::SapHana) {
        options = QStringList{
            QStringLiteral("INTEGER"), QStringLiteral("BIGINT"), QStringLiteral("NVARCHAR(255)"),
            QStringLiteral("DECIMAL(18,2)"), QStringLiteral("DOUBLE"), QStringLiteral("BOOLEAN"),
            QStringLiteral("DATE"), QStringLiteral("TIME"), QStringLiteral("TIMESTAMP"),
            QStringLiteral("VARBINARY(255)"), QStringLiteral("CLOB"), QStringLiteral("NCLOB"),
            QStringLiteral("BLOB"),
        };
    } else if (kind == K::SpannerPostgres) {
        options = QStringList{
            QStringLiteral("bigint"), QStringLiteral("text"), QStringLiteral("varchar(255)"),
            QStringLiteral("bytea"), QStringLiteral("boolean"), QStringLiteral("numeric"),
            QStringLiteral("real"), QStringLiteral("double precision"), QStringLiteral("date"),
            QStringLiteral("timestamptz"), QStringLiteral("uuid"), QStringLiteral("jsonb"),
            QStringLiteral("text[]"),
        };
    } else if (kind == K::Spanner) {
        options = QStringList{
            QStringLiteral("INT64"), QStringLiteral("STRING(MAX)"), QStringLiteral("BYTES(MAX)"),
            QStringLiteral("BOOL"), QStringLiteral("NUMERIC"), QStringLiteral("FLOAT64"),
            QStringLiteral("FLOAT32"), QStringLiteral("DATE"), QStringLiteral("TIMESTAMP"),
            QStringLiteral("UUID"), QStringLiteral("JSON"), QStringLiteral("ARRAY<STRING(MAX)>"),
            QStringLiteral("ARRAY<FLOAT64>"),
        };
    } else if (kind == K::BigQuery) {
        options = QStringList{
            QStringLiteral("STRING"), QStringLiteral("INT64"), QStringLiteral("FLOAT64"),
            QStringLiteral("NUMERIC"), QStringLiteral("BIGNUMERIC"), QStringLiteral("BOOL"),
            QStringLiteral("BYTES"), QStringLiteral("DATE"), QStringLiteral("TIME"),
            QStringLiteral("DATETIME"), QStringLiteral("TIMESTAMP"), QStringLiteral("JSON"),
            QStringLiteral("GEOGRAPHY"), QStringLiteral("ARRAY<STRING>"),
            QStringLiteral("ARRAY<FLOAT64>"),
        };
    } else if (kind == K::ManticoreSearch) {
        options = QStringList{
            QStringLiteral("TEXT"), QStringLiteral("STRING"), QStringLiteral("INT"),
            QStringLiteral("BIGINT"), QStringLiteral("FLOAT"), QStringLiteral("BOOL"),
            QStringLiteral("JSON"), QStringLiteral("MULTI"), QStringLiteral("MULTI64"),
            QStringLiteral("TIMESTAMP"), QStringLiteral("UUID"),
        };
    } else if (kind == K::Ignite3 || kind == K::Ignite2) {
        options = QStringList{
            QStringLiteral("INTEGER"), QStringLiteral("BIGINT"), QStringLiteral("SMALLINT"),
            QStringLiteral("TINYINT"), QStringLiteral("VARCHAR(255)"), QStringLiteral("VARBINARY(255)"),
            QStringLiteral("BOOLEAN"), QStringLiteral("DECIMAL(18,2)"), QStringLiteral("REAL"),
            QStringLiteral("DOUBLE"), QStringLiteral("UUID"), QStringLiteral("DATE"),
            QStringLiteral("TIME"), QStringLiteral("TIMESTAMP"),
        };
        if (kind == K::Ignite3) options << QStringLiteral("TIMESTAMP WITH LOCAL TIME ZONE");
    } else if (usesOracleSql(kind) || kind == K::YashanDb) {
        options = QStringList{
            QStringLiteral("NUMBER"), QStringLiteral("NUMBER(18,2)"), QStringLiteral("VARCHAR2(255)"),
            QStringLiteral("DATE"), QStringLiteral("TIMESTAMP"), QStringLiteral("CLOB"),
            QStringLiteral("BLOB"),
        };
    } else if (kind == K::Dameng) {
        options = QStringList{
            QStringLiteral("INT"), QStringLiteral("BIGINT"), QStringLiteral("SMALLINT"),
            QStringLiteral("TINYINT"), QStringLiteral("BIT"), QStringLiteral("DECIMAL(18,2)"),
            QStringLiteral("NUMBER"), QStringLiteral("FLOAT"), QStringLiteral("DOUBLE"),
            QStringLiteral("VARCHAR(255)"), QStringLiteral("CHAR(1)"), QStringLiteral("DATE"),
            QStringLiteral("TIME"), QStringLiteral("TIMESTAMP"), QStringLiteral("DATETIME"),
            QStringLiteral("VARBINARY(255)"), QStringLiteral("CLOB"), QStringLiteral("BLOB"),
        };
    } else if (kind == K::SQLServer) {
        options = QStringList{
            QStringLiteral("INT"), QStringLiteral("BIGINT"), QStringLiteral("NVARCHAR(255)"),
            QStringLiteral("VARCHAR(255)"), QStringLiteral("DECIMAL(18,2)"), QStringLiteral("BIT"),
            QStringLiteral("DATETIME2"), QStringLiteral("VARBINARY(MAX)"),
        };
    } else if (kind == K::Firebird) {
        options = QStringList{
            QStringLiteral("INTEGER"), QStringLiteral("BIGINT"), QStringLiteral("SMALLINT"),
            QStringLiteral("INT128"), QStringLiteral("NUMERIC(18, 2)"),
            QStringLiteral("DECIMAL(18, 2)"), QStringLiteral("DOUBLE PRECISION"),
            QStringLiteral("FLOAT"), QStringLiteral("DECFLOAT(34)"),
            QStringLiteral("VARCHAR(255)"), QStringLiteral("CHAR(32)"),
            QStringLiteral("BLOB SUB_TYPE TEXT"), QStringLiteral("BLOB SUB_TYPE BINARY"),
            QStringLiteral("DATE"), QStringLiteral("TIME"), QStringLiteral("TIMESTAMP"),
            QStringLiteral("TIMESTAMP WITH TIME ZONE"), QStringLiteral("BOOLEAN"),
        };
    } else if (kind == K::MariaDB) {
        options = QStringList{
            QStringLiteral("INT"), QStringLiteral("BIGINT"), QStringLiteral("SMALLINT"),
            QStringLiteral("TINYINT"), QStringLiteral("VARCHAR(255)"), QStringLiteral("CHAR(36)"),
            QStringLiteral("TEXT"), QStringLiteral("LONGTEXT"), QStringLiteral("DECIMAL(18,2)"),
            QStringLiteral("DOUBLE"), QStringLiteral("BOOLEAN"), QStringLiteral("DATE"),
            QStringLiteral("DATETIME"), QStringLiteral("DATETIME(6)"), QStringLiteral("TIMESTAMP"),
            QStringLiteral("TIMESTAMP(6)"), QStringLiteral("JSON"), QStringLiteral("UUID"),
            QStringLiteral("INET4"), QStringLiteral("INET6"), QStringLiteral("VECTOR(1536)"),
            QStringLiteral("VECTOR(768)"), QStringLiteral("BLOB"), QStringLiteral("LONGBLOB"),
        };
    } else if (usesTranswarpWarehouse(kind)) {
        options = QStringList{
            QStringLiteral("INT"), QStringLiteral("BIGINT"), QStringLiteral("STRING"),
            QStringLiteral("VARCHAR(255)"), QStringLiteral("DECIMAL(18,2)"),
            QStringLiteral("BOOLEAN"), QStringLiteral("DATE"), QStringLiteral("TIMESTAMP"),
            QStringLiteral("BINARY"),
        };
    } else if (isInterSystems(kind)) {
        options = QStringList{
            QStringLiteral("INTEGER"), QStringLiteral("BIGINT"), QStringLiteral("VARCHAR"),
            QStringLiteral("NVARCHAR"), QStringLiteral("DECIMAL"), QStringLiteral("DOUBLE"),
            QStringLiteral("DATE"), QStringLiteral("TIME"), QStringLiteral("TIMESTAMP"),
            QStringLiteral("BIT"), QStringLiteral("VARBINARY"),
        };
    } else if (isStreamingSql(kind)) {
        options = QStringList{
            QStringLiteral("smallint"), QStringLiteral("integer"), QStringLiteral("bigint"),
            QStringLiteral("varchar"), QStringLiteral("text"), QStringLiteral("numeric"),
            QStringLiteral("boolean"), QStringLiteral("date"), QStringLiteral("timestamp"),
            QStringLiteral("timestamptz"), QStringLiteral("jsonb"), QStringLiteral("bytea"),
            QStringLiteral("integer[]"),
        };
    } else if (usesNativePostgres(kind)) {
        options = QStringList{
            QStringLiteral("integer"), QStringLiteral("bigint"), QStringLiteral("varchar(255)"),
            QStringLiteral("text"), QStringLiteral("numeric(18,2)"), QStringLiteral("boolean"),
            QStringLiteral("timestamp"), QStringLiteral("date"), QStringLiteral("jsonb"),
            QStringLiteral("uuid"), QStringLiteral("bytea"),
        };
    } else {
        options = QStringList{
            QStringLiteral("INT"), QStringLiteral("BIGINT"), QStringLiteral("VARCHAR(255)"),
            QStringLiteral("TEXT"), QStringLiteral("DECIMAL(18,2)"), QStringLiteral("TINYINT"),
            QStringLiteral("DATETIME"), QStringLiteral("TIMESTAMP"), QStringLiteral("DATE"),
            QStringLiteral("JSON"), QStringLiteral("BLOB"),
        };
    }
    if (isMySqlFamily(kind)) {
        options << QStringLiteral("INT UNSIGNED") << QStringLiteral("BIGINT UNSIGNED")
                << QStringLiteral("TINYINT UNSIGNED") << QStringLiteral("SMALLINT UNSIGNED")
                << QStringLiteral("MEDIUMINT UNSIGNED") << QStringLiteral("DECIMAL(18,2) UNSIGNED");
    }
    return options;
}

} // namespace quesail
