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
    return isMySqlFamily(kind) || kind == K::GBase8a;
}

bool isPostgresDimensionFamily(K kind) {
    return usesPostgresCompatibleSql(kind) || kind == K::PolarDbPostgres ||
           kind == K::TimescaleDb || kind == K::Doltgres || kind == K::Cloudberry ||
           kind == K::OpenTenBase || kind == K::GBase8c || kind == K::HighGo ||
           kind == K::Vastbase || kind == K::IvorySql || kind == K::UxDb ||
           kind == K::Kingbase || kind == K::OpenGauss || kind == K::GaussDb ||
           kind == K::MogDb;
}

bool isOracleDimensionFamily(K kind) {
    return usesOracleSql(kind) || kind == K::YashanDb || kind == K::Oscar || kind == K::SunDb;
}

bool isInformixDimensionFamily(K kind) {
    return kind == K::Informix || kind == K::GBase8s;
}

QString extractLeadingTypeKey(const QString &type, QString *trailingOut = nullptr,
                              int *headEndOut = nullptr) {
    const QString trimmed = type.trimmed();
    // Match multi-word SQL type names cleanly first.
    static const QRegularExpression kMultiWordRe(
        QStringLiteral(R"re(^(NATIONAL\s+CHARACTER\s+VARYING|NATIONAL\s+CHAR\s+VARYING|NATIONAL\s+CHARACTER|NATIONAL\s+CHAR|CHARACTER\s+VARYING|CHAR\s+VARYING|BIT\s+VARYING|DOUBLE\s+PRECISION|TIME\s+WITH\s+TIME\s+ZONE|TIME\s+WITHOUT\s+TIME\s+ZONE|TIMESTAMP\s+WITH\s+TIME\s+ZONE|TIMESTAMP\s+WITHOUT\s+TIME\s+ZONE|TIMESTAMP\s+WITH\s+LOCAL\s+TIME\s+ZONE|BINARY_FLOAT|BINARY_DOUBLE|[A-Za-z_][A-Za-z0-9_]*)\b)re"),
        QRegularExpression::CaseInsensitiveOption);
    const QRegularExpressionMatch m = kMultiWordRe.match(trimmed);
    if (!m.hasMatch()) {
        if (trailingOut) *trailingOut = {};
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
        QStringLiteral("SIMPLEAGGREGATEFUNCTION"), QStringLiteral("AGGREGATEFUNCTION"),
    };
    return kWrappers.contains(upperKey);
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
    if (columnTypeHasChoiceMembers(type)) return parts;
    static const QRegularExpression kDimRe(
        QStringLiteral(R"re(\(\s*([0-9]+|MAX)(?:\s*,\s*([0-9]+))?\s*\))re"),
        QRegularExpression::CaseInsensitiveOption);
    const QRegularExpressionMatch match = kDimRe.match(type);
    if (!match.hasMatch()) return parts;
    parts.hasDimensions = true;
    parts.length = match.captured(1).toUpper();
    parts.scale = match.captured(2);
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

    const QString rawKey = extractLeadingTypeKey(trimmed);
    if (rawKey.isEmpty() || isWrapperOrParameterizedCustomType(rawKey)) {
        spec.kind = ColumnDimensionKind::LengthOnly;
        spec.allowsLength = !columnTypeHasChoiceMembers(trimmed);
        return spec;
    }

    const QString key = baseTemporalKey(rawKey);
    const bool mysqlFam = isMySqlDimensionFamily(kind);
    const bool pgFam = isPostgresDimensionFamily(kind);
    const bool oraFam = isOracleDimensionFamily(kind);
    const bool infFam = isInformixDimensionFamily(kind);
    const bool isMssql = (kind == K::SQLServer);
    const bool isFirebird = (kind == K::Firebird);
    const bool isSpannerKind = isSpanner(kind);

    // Precision + optional scale types.
    static const QSet<QString> kPrecisionTypes{
        QStringLiteral("DECIMAL"), QStringLiteral("DEC"), QStringLiteral("NUMERIC"),
        QStringLiteral("NUMBER"), QStringLiteral("FIXED"), QStringLiteral("BIGNUMERIC"),
        QStringLiteral("SMALLDECIMAL"), QStringLiteral("DECIMALV2"), QStringLiteral("DECIMALV3"),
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
    if (kLengthOnlyTypes.contains(key) ||
        (kind == K::Access && key == QLatin1String("TEXT")) ||
        (pgFam && key == QLatin1String("BIT"))) {
        spec.kind = ColumnDimensionKind::LengthOnly;
        spec.allowsLength = true;
        spec.isKnownBuiltin = true;
        return spec;
    }

    // MySQL legacy integer display width (e.g. INT(11), BIGINT(20)).
    static const QSet<QString> kMySqlIntTypes{
        QStringLiteral("TINYINT"), QStringLiteral("SMALLINT"), QStringLiteral("MEDIUMINT"),
        QStringLiteral("INT"), QStringLiteral("INTEGER"), QStringLiteral("BIGINT"),
        QStringLiteral("INT1"), QStringLiteral("INT2"), QStringLiteral("INT3"),
        QStringLiteral("INT4"), QStringLiteral("INT8"),
    };
    if (mysqlFam && kMySqlIntTypes.contains(key)) {
        spec.kind = ColumnDimensionKind::LegacyDisplayWidth;
        spec.allowsLength = true;
        spec.isKnownBuiltin = true;
        return spec;
    }

    // Fractional-second temporal types (Firebird, SQLite, Access do NOT accept (p)).
    static const QSet<QString> kTemporalWithFrac{
        QStringLiteral("TIME"), QStringLiteral("TIMETZ"),
        QStringLiteral("TIMESTAMP"), QStringLiteral("TIMESTAMPTZ"),
        QStringLiteral("DATETIME"), QStringLiteral("DATETIME2"),
        QStringLiteral("DATETIMEOFFSET"), QStringLiteral("INTERVAL"),
    };
    if (kTemporalWithFrac.contains(key)) {
        if (isFirebird || kind == K::SQLite || kind == K::Access) {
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
        QStringLiteral("HUGEINT"), QStringLiteral("LARGEINT"), QStringLiteral("BYTEINT"),
        QStringLiteral("UINT8"), QStringLiteral("UINT16"), QStringLiteral("UINT32"),
        QStringLiteral("UINT64"), QStringLiteral("LONG"), QStringLiteral("SHORT"),
        QStringLiteral("COUNTER"), QStringLiteral("SERIAL"), QStringLiteral("SMALLSERIAL"),
        QStringLiteral("BIGSERIAL"), QStringLiteral("SERIAL8"),
        QStringLiteral("BOOLEAN"), QStringLiteral("BOOL"), QStringLiteral("YESNO"),
        QStringLiteral("BIT"), QStringLiteral("DATE"), QStringLiteral("SMALLDATETIME"),
        QStringLiteral("UUID"), QStringLiteral("UNIQUEIDENTIFIER"), QStringLiteral("GUID"),
        QStringLiteral("TEXT"), QStringLiteral("TINYTEXT"), QStringLiteral("MEDIUMTEXT"),
        QStringLiteral("LONGTEXT"), QStringLiteral("NTEXT"),
        QStringLiteral("CLOB"), QStringLiteral("NCLOB"),
        QStringLiteral("BLOB"), QStringLiteral("TINYBLOB"), QStringLiteral("MEDIUMBLOB"),
        QStringLiteral("LONGBLOB"), QStringLiteral("BYTEA"),
        QStringLiteral("JSON"), QStringLiteral("JSONB"), QStringLiteral("XML"),
        QStringLiteral("IMAGE"), QStringLiteral("DOUBLE"), QStringLiteral("DOUBLE PRECISION"),
        QStringLiteral("FLOAT"), QStringLiteral("FLOAT4"), QStringLiteral("FLOAT8"),
        QStringLiteral("REAL"), QStringLiteral("BINARY_FLOAT"), QStringLiteral("BINARY_DOUBLE"),
        QStringLiteral("SINGLE"), QStringLiteral("CURRENCY"), QStringLiteral("MONEY"),
        QStringLiteral("SMALLMONEY"), QStringLiteral("ROWID"), QStringLiteral("UROWID"),
        QStringLiteral("INET"), QStringLiteral("CIDR"), QStringLiteral("MACADDR"),
    };
    if (kFixedScalars.contains(key) || (oraFam && key == QLatin1String("LONG"))) {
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
        // Strip accidental (N), (N, M), or (MAX) right after a fixed-width scalar type
        // while preserving trailing clauses (e.g. WITH TIME ZONE, SUB_TYPE TEXT, []).
        static const QRegularExpression kStripDimRe(
            QStringLiteral(R"re(^((?:DOUBLE\s+PRECISION|BIGINT|INTEGER|INT128|INT64|INT32|INT16|INT8|INT4|INT2|INT1|HUGEINT|LARGEINT|BYTEINT|UINT64|UINT32|UINT16|UINT8|SMALLINT|TINYINT|MEDIUMINT|INT|LONG|SHORT|COUNTER|SERIAL8|BIGSERIAL|SMALLSERIAL|SERIAL|BOOLEAN|BOOL|YESNO|BIT|DATE|SMALLDATETIME|DATETIME2|DATETIMEOFFSET|DATETIME|TIMESTAMP|TIME|TIMESTAMPTZ|TIMETZ|UUID|UNIQUEIDENTIFIER|GUID|TINYTEXT|MEDIUMTEXT|LONGTEXT|NTEXT|TEXT|NCLOB|CLOB|TINYBLOB|MEDIUMBLOB|LONGBLOB|BLOB|BYTEA|JSONB|JSON|XML|IMAGE|BINARY_FLOAT|BINARY_DOUBLE|DOUBLE|FLOAT8|FLOAT4|FLOAT|REAL|SINGLE|CURRENCY|SMALLMONEY|MONEY|UROWID|ROWID|INET|CIDR|MACADDR))\s*\(\s*(?:[0-9]+(?:\s*,\s*[0-9]+)?|MAX)\s*\)(.*)$)re"),
            QRegularExpression::CaseInsensitiveOption);
        const QRegularExpressionMatch dimMatch = kStripDimRe.match(trimmed);
        if (!dimMatch.hasMatch()) return trimmed;
        const QString head = dimMatch.captured(1);
        const QString rest = dimMatch.captured(2).trimmed();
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
    static const QRegularExpression kValidScale(QStringLiteral(R"(^[0-9]+$)"));

    const ColumnDimensionParts existing = extractColumnTypeDimensions(currentType);
    const QString length = editingScale ? existing.length : newLength.trimmed().toUpper();
    const QString scale = spec.allowsScale ? (editingScale ? newScale.trimmed() : existing.scale) : QString{};

    if (!length.isEmpty() && !kValidLength.match(length).hasMatch()) return currentType;
    if (length == QLatin1String("0") && spec.kind != ColumnDimensionKind::FractionalSeconds) return currentType;
    if (!scale.isEmpty() && !kValidScale.match(scale).hasMatch()) return currentType;
    if (length == QLatin1String("MAX") && !spec.allowsMax) return currentType;
    if (editingScale && length.isEmpty() && !scale.isEmpty()) return currentType;

    const QString suffix = length.isEmpty()
                               ? QString{}
                               : (QLatin1Char('(') + length +
                                  (scale.isEmpty() ? QString{} : (QLatin1Char(',') + scale)) +
                                  QLatin1Char(')'));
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

} // namespace quesail
