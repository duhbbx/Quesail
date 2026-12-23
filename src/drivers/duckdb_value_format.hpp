// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include <QString>
#include <QStringList>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace quesail::duckdb_fmt {

// Pure helpers (unit-testable even when built without libduckdb headers).
inline QString formatDuckDbUuidParts(uint64_t lower, int64_t upper) {
    // DuckDB stores UUID upper 64 bits with the sign bit flipped for ordering.
    const uint64_t hi = uint64_t(upper) ^ (uint64_t(1) << 63);
    const uint64_t lo = lower;
    const uint32_t p1 = uint32_t((hi >> 32) & 0xFFFFFFFFu);
    const uint16_t p2 = uint16_t((hi >> 16) & 0xFFFFu);
    const uint16_t p3 = uint16_t(hi & 0xFFFFu);
    const uint16_t p4 = uint16_t((lo >> 48) & 0xFFFFu);
    const uint64_t p5 = lo & 0x0000FFFFFFFFFFFFULL;
    return QStringLiteral("%1-%2-%3-%4-%5")
        .arg(p1, 8, 16, QLatin1Char('0'))
        .arg(p2, 4, 16, QLatin1Char('0'))
        .arg(p3, 4, 16, QLatin1Char('0'))
        .arg(p4, 4, 16, QLatin1Char('0'))
        .arg(qulonglong(p5), 12, 16, QLatin1Char('0'));
}

inline QString formatDuckDbBitstringBytes(const uint8_t *bytes, size_t len) {
    if (!bytes || len == 0)
        return {};
    const uint8_t padding = bytes[0];
    if (len == 1)
        return {};
    const size_t dataBits = (len - 1) * 8;
    if (padding >= dataBits)
        return {};
    QString out;
    out.reserve(int(dataBits - padding));
    for (size_t bitIdx = size_t(padding); bitIdx < dataBits; ++bitIdx) {
        const size_t bytePos = 1 + (bitIdx / 8);
        const int shift = 7 - int(bitIdx % 8);
        out.append(((bytes[bytePos] >> shift) & 1u) ? QLatin1Char('1') : QLatin1Char('0'));
    }
    return out;
}

inline QString quoteDuckDbJsonString(const QString &s) {
    QString out;
    out.reserve(s.size() + 2);
    out.append(QLatin1Char('"'));
    for (int i = 0; i < int(s.size()); ++i) {
        const QChar ch = s.at(i);
        const ushort uc = ch.unicode();
        if (ch == QLatin1Char('"')) out.append(QStringLiteral("\\\""));
        else if (ch == QLatin1Char('\\')) out.append(QStringLiteral("\\\\"));
        else if (ch == QLatin1Char('\b')) out.append(QStringLiteral("\\b"));
        else if (ch == QLatin1Char('\f')) out.append(QStringLiteral("\\f"));
        else if (ch == QLatin1Char('\n')) out.append(QStringLiteral("\\n"));
        else if (ch == QLatin1Char('\r')) out.append(QStringLiteral("\\r"));
        else if (ch == QLatin1Char('\t')) out.append(QStringLiteral("\\t"));
        else if (uc < 0x20u) {
            out.append(QStringLiteral("\\u%1").arg(uint(uc), 4, 16, QLatin1Char('0')));
        } else {
            out.append(ch);
        }
    }
    out.append(QLatin1Char('"'));
    return out;
}

#ifdef DUCKDB_C_API

template <typename T>
inline T readVecValue(const void *data, idx_t row) {
    T v{};
    std::memcpy(&v, static_cast<const char *>(data) + sizeof(T) * row, sizeof(T));
    return v;
}

inline QString formatDuckDbLogicalTypeName(duckdb_logical_type ltype, int depth = 0) {
    if (!ltype || depth > 8)
        return {};
    if (char *alias = duckdb_logical_type_get_alias(ltype)) {
        const QString aliasStr = QString::fromUtf8(alias).trimmed();
        duckdb_free(alias);
        if (!aliasStr.isEmpty())
            return aliasStr;
    }
    const duckdb_type kind = duckdb_get_type_id(ltype);
    switch (kind) {
    case DUCKDB_TYPE_BOOLEAN: return QStringLiteral("BOOLEAN");
    case DUCKDB_TYPE_TINYINT: return QStringLiteral("TINYINT");
    case DUCKDB_TYPE_SMALLINT: return QStringLiteral("SMALLINT");
    case DUCKDB_TYPE_INTEGER: return QStringLiteral("INTEGER");
    case DUCKDB_TYPE_BIGINT: return QStringLiteral("BIGINT");
    case DUCKDB_TYPE_UTINYINT: return QStringLiteral("UTINYINT");
    case DUCKDB_TYPE_USMALLINT: return QStringLiteral("USMALLINT");
    case DUCKDB_TYPE_UINTEGER: return QStringLiteral("UINTEGER");
    case DUCKDB_TYPE_UBIGINT: return QStringLiteral("UBIGINT");
    case DUCKDB_TYPE_HUGEINT: return QStringLiteral("HUGEINT");
    case DUCKDB_TYPE_UHUGEINT: return QStringLiteral("UHUGEINT");
    case DUCKDB_TYPE_FLOAT: return QStringLiteral("FLOAT");
    case DUCKDB_TYPE_DOUBLE: return QStringLiteral("DOUBLE");
    case DUCKDB_TYPE_DATE: return QStringLiteral("DATE");
    case DUCKDB_TYPE_TIME: return QStringLiteral("TIME");
    case DUCKDB_TYPE_TIME_TZ: return QStringLiteral("TIME WITH TIME ZONE");
    case DUCKDB_TYPE_TIMESTAMP: return QStringLiteral("TIMESTAMP");
    case DUCKDB_TYPE_TIMESTAMP_TZ: return QStringLiteral("TIMESTAMP WITH TIME ZONE");
    case DUCKDB_TYPE_TIMESTAMP_S: return QStringLiteral("TIMESTAMP_S");
    case DUCKDB_TYPE_TIMESTAMP_MS: return QStringLiteral("TIMESTAMP_MS");
    case DUCKDB_TYPE_TIMESTAMP_NS: return QStringLiteral("TIMESTAMP_NS");
    case DUCKDB_TYPE_INTERVAL: return QStringLiteral("INTERVAL");
    case DUCKDB_TYPE_VARCHAR: return QStringLiteral("VARCHAR");
    case DUCKDB_TYPE_BLOB: return QStringLiteral("BLOB");
    case DUCKDB_TYPE_UUID: return QStringLiteral("UUID");
    case DUCKDB_TYPE_BIT: return QStringLiteral("BIT");
    case DUCKDB_TYPE_ENUM: return QStringLiteral("ENUM");
    case DUCKDB_TYPE_DECIMAL:
        return QStringLiteral("DECIMAL(%1,%2)")
            .arg(duckdb_decimal_width(ltype))
            .arg(duckdb_decimal_scale(ltype));
    case DUCKDB_TYPE_LIST: {
        duckdb_logical_type child = duckdb_list_type_child_type(ltype);
        const QString inner = formatDuckDbLogicalTypeName(child, depth + 1);
        duckdb_destroy_logical_type(&child);
        return QStringLiteral("LIST<%1>").arg(inner.isEmpty() ? QStringLiteral("ANY") : inner);
    }
    case DUCKDB_TYPE_ARRAY: {
        duckdb_logical_type child = duckdb_array_type_child_type(ltype);
        const QString inner = formatDuckDbLogicalTypeName(child, depth + 1);
        const idx_t sz = duckdb_array_type_array_size(ltype);
        duckdb_destroy_logical_type(&child);
        return QStringLiteral("ARRAY<%1>[%2]")
            .arg(inner.isEmpty() ? QStringLiteral("ANY") : inner)
            .arg(qulonglong(sz));
    }
    case DUCKDB_TYPE_MAP: {
        duckdb_logical_type kType = duckdb_map_type_key_type(ltype);
        duckdb_logical_type vType = duckdb_map_type_value_type(ltype);
        const QString kName = formatDuckDbLogicalTypeName(kType, depth + 1);
        const QString vName = formatDuckDbLogicalTypeName(vType, depth + 1);
        duckdb_destroy_logical_type(&kType);
        duckdb_destroy_logical_type(&vType);
        return QStringLiteral("MAP<%1, %2>")
            .arg(kName.isEmpty() ? QStringLiteral("ANY") : kName,
                 vName.isEmpty() ? QStringLiteral("ANY") : vName);
    }
    case DUCKDB_TYPE_STRUCT: {
        const idx_t count = duckdb_struct_type_child_count(ltype);
        QStringList parts;
        for (idx_t i = 0; i < count && i < 64; ++i) {
            char *cname = duckdb_struct_type_child_name(ltype, i);
            duckdb_logical_type ctype = duckdb_struct_type_child_type(ltype, i);
            const QString fieldName = cname ? QString::fromUtf8(cname) : QString::number(qulonglong(i));
            if (cname) duckdb_free(cname);
            const QString fieldType = formatDuckDbLogicalTypeName(ctype, depth + 1);
            duckdb_destroy_logical_type(&ctype);
            parts << (fieldName + QLatin1Char(' ') + (fieldType.isEmpty() ? QStringLiteral("ANY") : fieldType));
        }
        return QStringLiteral("STRUCT(%1)").arg(parts.join(QStringLiteral(", ")));
    }
    case DUCKDB_TYPE_UNION: {
        const idx_t count = duckdb_union_type_member_count(ltype);
        QStringList parts;
        for (idx_t i = 0; i < count && i < 64; ++i) {
            char *mname = duckdb_union_type_member_name(ltype, i);
            duckdb_logical_type mtype = duckdb_union_type_member_type(ltype, i);
            const QString memberName = mname ? QString::fromUtf8(mname) : QString::number(qulonglong(i));
            if (mname) duckdb_free(mname);
            const QString memberType = formatDuckDbLogicalTypeName(mtype, depth + 1);
            duckdb_destroy_logical_type(&mtype);
            parts << (memberName + QLatin1Char(' ') + (memberType.isEmpty() ? QStringLiteral("ANY") : memberType));
        }
        return QStringLiteral("UNION(%1)").arg(parts.join(QStringLiteral(", ")));
    }
    default:
        return QStringLiteral("VARCHAR");
    }
}

inline QString formatDuckDbScalarValue(duckdb_logical_type ltype, duckdb_type kind, const void *data, idx_t row,
                                       bool &ok) {
    ok = true;
    duckdb_value val = nullptr;
    switch (kind) {
    case DUCKDB_TYPE_BOOLEAN: val = duckdb_create_bool(readVecValue<bool>(data, row)); break;
    case DUCKDB_TYPE_TINYINT: val = duckdb_create_int8(readVecValue<int8_t>(data, row)); break;
    case DUCKDB_TYPE_SMALLINT: val = duckdb_create_int16(readVecValue<int16_t>(data, row)); break;
    case DUCKDB_TYPE_INTEGER: val = duckdb_create_int32(readVecValue<int32_t>(data, row)); break;
    case DUCKDB_TYPE_BIGINT: val = duckdb_create_int64(readVecValue<int64_t>(data, row)); break;
    case DUCKDB_TYPE_UTINYINT: val = duckdb_create_uint8(readVecValue<uint8_t>(data, row)); break;
    case DUCKDB_TYPE_USMALLINT: val = duckdb_create_uint16(readVecValue<uint16_t>(data, row)); break;
    case DUCKDB_TYPE_UINTEGER: val = duckdb_create_uint32(readVecValue<uint32_t>(data, row)); break;
    case DUCKDB_TYPE_UBIGINT: val = duckdb_create_uint64(readVecValue<uint64_t>(data, row)); break;
    case DUCKDB_TYPE_HUGEINT: val = duckdb_create_hugeint(readVecValue<duckdb_hugeint>(data, row)); break;
    case DUCKDB_TYPE_UHUGEINT: val = duckdb_create_uhugeint(readVecValue<duckdb_uhugeint>(data, row)); break;
    case DUCKDB_TYPE_FLOAT: val = duckdb_create_float(readVecValue<float>(data, row)); break;
    case DUCKDB_TYPE_DOUBLE: val = duckdb_create_double(readVecValue<double>(data, row)); break;
    case DUCKDB_TYPE_DATE: val = duckdb_create_date(readVecValue<duckdb_date>(data, row)); break;
    case DUCKDB_TYPE_TIME: val = duckdb_create_time(readVecValue<duckdb_time>(data, row)); break;
    case DUCKDB_TYPE_TIME_TZ: val = duckdb_create_time_tz_value(readVecValue<duckdb_time_tz>(data, row)); break;
    case DUCKDB_TYPE_TIMESTAMP: val = duckdb_create_timestamp(readVecValue<duckdb_timestamp>(data, row)); break;
    case DUCKDB_TYPE_TIMESTAMP_TZ: val = duckdb_create_timestamp_tz(readVecValue<duckdb_timestamp>(data, row)); break;
    case DUCKDB_TYPE_TIMESTAMP_S: val = duckdb_create_timestamp_s(readVecValue<duckdb_timestamp_s>(data, row)); break;
    case DUCKDB_TYPE_TIMESTAMP_MS: val = duckdb_create_timestamp_ms(readVecValue<duckdb_timestamp_ms>(data, row)); break;
    case DUCKDB_TYPE_TIMESTAMP_NS: val = duckdb_create_timestamp_ns(readVecValue<duckdb_timestamp_ns>(data, row)); break;
    case DUCKDB_TYPE_INTERVAL: val = duckdb_create_interval(readVecValue<duckdb_interval>(data, row)); break;
    case DUCKDB_TYPE_DECIMAL: {
        auto lower = [](int64_t v) { return duckdb_hugeint{uint64_t(v), v < 0 ? -1 : 0}; };
        duckdb_hugeint v{};
        switch (duckdb_decimal_internal_type(ltype)) {
        case DUCKDB_TYPE_SMALLINT: v = lower(readVecValue<int16_t>(data, row)); break;
        case DUCKDB_TYPE_INTEGER: v = lower(readVecValue<int32_t>(data, row)); break;
        case DUCKDB_TYPE_BIGINT: v = lower(readVecValue<int64_t>(data, row)); break;
        case DUCKDB_TYPE_HUGEINT: v = readVecValue<duckdb_hugeint>(data, row); break;
        default: ok = false; return {};
        }
        val = duckdb_create_decimal({duckdb_decimal_width(ltype), duckdb_decimal_scale(ltype), v});
        break;
    }
    default:
        ok = false;
        return {};
    }
    if (!val) {
        ok = false;
        return {};
    }
    char *text = duckdb_get_varchar(val);
    duckdb_destroy_value(&val);
    if (!text)
        return {};
    const QString out = QString::fromUtf8(text);
    duckdb_free(text);
    return out;
}

inline QString formatDuckDbValueAsJsonToken(duckdb_logical_type ltype, duckdb_vector vector, idx_t row,
                                            int maxCell, bool &cellTruncated, int depth) {
    if (!ltype || !vector)
        return QStringLiteral("null");
    if (depth > 16) {
        cellTruncated = true;
        return quoteDuckDbJsonString(QStringLiteral("..."));
    }
    const auto *validity = duckdb_vector_get_validity(vector);
    if (validity && !duckdb_validity_row_is_valid(const_cast<uint64_t *>(validity), row))
        return QStringLiteral("null");

    const duckdb_type kind = duckdb_get_type_id(ltype);
    const auto *data = duckdb_vector_get_data(vector);

    if (kind == DUCKDB_TYPE_VARCHAR) {
        auto s = readVecValue<duckdb_string_t>(data, row);
        const uint32_t rawLen = duckdb_string_t_length(s);
        const int take = int(rawLen > uint32_t(maxCell) ? uint32_t(maxCell) : rawLen);
        if (rawLen > uint32_t(maxCell)) cellTruncated = true;
        const QString str = QString::fromUtf8(duckdb_string_t_data(&s), take);
        return quoteDuckDbJsonString(str);
    }
    if (kind == DUCKDB_TYPE_BLOB) {
        auto s = readVecValue<duckdb_string_t>(data, row);
        const uint32_t rawLen = duckdb_string_t_length(s);
        const int take = int(rawLen > uint32_t(maxCell) ? uint32_t(maxCell) : rawLen);
        if (rawLen > uint32_t(maxCell)) cellTruncated = true;
        const QByteArray raw(duckdb_string_t_data(&s), take);
        return quoteDuckDbJsonString(QStringLiteral("\\x") + QString::fromLatin1(raw.toHex()));
    }
    if (kind == DUCKDB_TYPE_UUID) {
        const auto h = readVecValue<duckdb_hugeint>(data, row);
        return quoteDuckDbJsonString(formatDuckDbUuidParts(h.lower, h.upper));
    }
    if (kind == DUCKDB_TYPE_BIT) {
        auto s = readVecValue<duckdb_string_t>(data, row);
        const uint32_t rawLen = duckdb_string_t_length(s);
        const auto *bytes = reinterpret_cast<const uint8_t *>(duckdb_string_t_data(&s));
        return quoteDuckDbJsonString(formatDuckDbBitstringBytes(bytes, size_t(rawLen)));
    }
    if (kind == DUCKDB_TYPE_ENUM) {
        uint32_t idx = 0;
        switch (duckdb_enum_internal_type(ltype)) {
        case DUCKDB_TYPE_UTINYINT: idx = readVecValue<uint8_t>(data, row); break;
        case DUCKDB_TYPE_USMALLINT: idx = readVecValue<uint16_t>(data, row); break;
        case DUCKDB_TYPE_UINTEGER: idx = readVecValue<uint32_t>(data, row); break;
        default: return quoteDuckDbJsonString(QStringLiteral("<ENUM>"));
        }
        char *label = duckdb_enum_dictionary_value(ltype, idx_t(idx));
        const QString out = label ? QString::fromUtf8(label) : QString::number(idx);
        if (label) duckdb_free(label);
        return quoteDuckDbJsonString(out);
    }
    if (kind == DUCKDB_TYPE_BOOLEAN) {
        return readVecValue<bool>(data, row) ? QStringLiteral("true") : QStringLiteral("false");
    }
    if (kind == DUCKDB_TYPE_TINYINT || kind == DUCKDB_TYPE_SMALLINT || kind == DUCKDB_TYPE_INTEGER ||
        kind == DUCKDB_TYPE_BIGINT || kind == DUCKDB_TYPE_UTINYINT || kind == DUCKDB_TYPE_USMALLINT ||
        kind == DUCKDB_TYPE_UINTEGER || kind == DUCKDB_TYPE_UBIGINT || kind == DUCKDB_TYPE_HUGEINT ||
        kind == DUCKDB_TYPE_UHUGEINT || kind == DUCKDB_TYPE_DECIMAL) {
        bool ok = false;
        const QString s = formatDuckDbScalarValue(ltype, kind, data, row, ok);
        return ok ? s : QStringLiteral("null");
    }
    if (kind == DUCKDB_TYPE_FLOAT || kind == DUCKDB_TYPE_DOUBLE) {
        const double dv = (kind == DUCKDB_TYPE_FLOAT) ? double(readVecValue<float>(data, row))
                                                      : readVecValue<double>(data, row);
        bool ok = false;
        const QString s = formatDuckDbScalarValue(ltype, kind, data, row, ok);
        if (!ok) return QStringLiteral("null");
        if (s == QLatin1String("nan") || s == QLatin1String("NaN") || s.contains(QLatin1String("inf"), Qt::CaseInsensitive))
            return quoteDuckDbJsonString(s);
        Q_UNUSED(dv);
        return s;
    }
    if (kind == DUCKDB_TYPE_LIST) {
        const auto entry = readVecValue<duckdb_list_entry>(data, row);
        duckdb_vector childVec = duckdb_list_vector_get_child(vector);
        duckdb_logical_type childType = duckdb_list_type_child_type(ltype);
        QString out;
        out.append(QLatin1Char('['));
        for (idx_t i = 0; i < entry.length; ++i) {
            if (i > 0) out.append(QStringLiteral(", "));
            if (out.size() >= maxCell) {
                cellTruncated = true;
                out.append(QStringLiteral("..."));
                break;
            }
            out.append(formatDuckDbValueAsJsonToken(childType, childVec, entry.offset + i, maxCell, cellTruncated, depth + 1));
        }
        out.append(QLatin1Char(']'));
        duckdb_destroy_logical_type(&childType);
        return out;
    }
    if (kind == DUCKDB_TYPE_ARRAY) {
        const idx_t arrSize = duckdb_array_type_array_size(ltype);
        duckdb_vector childVec = duckdb_array_vector_get_child(vector);
        duckdb_logical_type childType = duckdb_array_type_child_type(ltype);
        const idx_t baseOffset = row * arrSize;
        QString out;
        out.append(QLatin1Char('['));
        for (idx_t i = 0; i < arrSize; ++i) {
            if (i > 0) out.append(QStringLiteral(", "));
            if (out.size() >= maxCell) {
                cellTruncated = true;
                out.append(QStringLiteral("..."));
                break;
            }
            out.append(formatDuckDbValueAsJsonToken(childType, childVec, baseOffset + i, maxCell, cellTruncated, depth + 1));
        }
        out.append(QLatin1Char(']'));
        duckdb_destroy_logical_type(&childType);
        return out;
    }
    if (kind == DUCKDB_TYPE_STRUCT) {
        const idx_t childCount = duckdb_struct_type_child_count(ltype);
        QString out;
        out.append(QLatin1Char('{'));
        for (idx_t i = 0; i < childCount; ++i) {
            if (i > 0) out.append(QStringLiteral(", "));
            if (out.size() >= maxCell) {
                cellTruncated = true;
                out.append(QStringLiteral("..."));
                break;
            }
            char *cname = duckdb_struct_type_child_name(ltype, i);
            const QString key = cname ? QString::fromUtf8(cname) : QString::number(qulonglong(i));
            if (cname) duckdb_free(cname);
            duckdb_logical_type ctype = duckdb_struct_type_child_type(ltype, i);
            duckdb_vector cvec = duckdb_struct_vector_get_child(vector, i);
            out.append(quoteDuckDbJsonString(key));
            out.append(QStringLiteral(": "));
            out.append(formatDuckDbValueAsJsonToken(ctype, cvec, row, maxCell, cellTruncated, depth + 1));
            duckdb_destroy_logical_type(&ctype);
        }
        out.append(QLatin1Char('}'));
        return out;
    }
    if (kind == DUCKDB_TYPE_MAP) {
        // DuckDB MAP is stored physically as LIST<STRUCT(key K, value V)>.
        const auto entry = readVecValue<duckdb_list_entry>(data, row);
        duckdb_vector listChildVec = duckdb_list_vector_get_child(vector);
        duckdb_vector keyVec = duckdb_struct_vector_get_child(listChildVec, 0);
        duckdb_vector valVec = duckdb_struct_vector_get_child(listChildVec, 1);
        duckdb_logical_type keyType = duckdb_map_type_key_type(ltype);
        duckdb_logical_type valType = duckdb_map_type_value_type(ltype);
        QString out;
        out.append(QLatin1Char('{'));
        for (idx_t i = 0; i < entry.length; ++i) {
            if (i > 0) out.append(QStringLiteral(", "));
            if (out.size() >= maxCell) {
                cellTruncated = true;
                out.append(QStringLiteral("..."));
                break;
            }
            QString kTok = formatDuckDbValueAsJsonToken(keyType, keyVec, entry.offset + i, maxCell, cellTruncated, depth + 1);
            if (!kTok.startsWith(QLatin1Char('"')))
                kTok = quoteDuckDbJsonString(kTok);
            out.append(kTok);
            out.append(QStringLiteral(": "));
            out.append(formatDuckDbValueAsJsonToken(valType, valVec, entry.offset + i, maxCell, cellTruncated, depth + 1));
        }
        out.append(QLatin1Char('}'));
        duckdb_destroy_logical_type(&keyType);
        duckdb_destroy_logical_type(&valType);
        return out;
    }
    if (kind == DUCKDB_TYPE_UNION) {
        // DuckDB UNION is stored physically as STRUCT(tag UTINYINT, member_0 ..., member_1 ...).
        duckdb_vector tagVec = duckdb_struct_vector_get_child(vector, 0);
        const auto *tagData = duckdb_vector_get_data(tagVec);
        const uint8_t tag = tagData ? readVecValue<uint8_t>(tagData, row) : 0;
        const idx_t memberCount = duckdb_union_type_member_count(ltype);
        if (idx_t(tag) >= memberCount)
            return QStringLiteral("null");
        char *mname = duckdb_union_type_member_name(ltype, idx_t(tag));
        const QString memberName = mname ? QString::fromUtf8(mname) : QString::number(tag);
        if (mname) duckdb_free(mname);
        duckdb_logical_type mtype = duckdb_union_type_member_type(ltype, idx_t(tag));
        duckdb_vector mvec = duckdb_struct_vector_get_child(vector, idx_t(tag) + 1);
        const QString valTok = formatDuckDbValueAsJsonToken(mtype, mvec, row, maxCell, cellTruncated, depth + 1);
        duckdb_destroy_logical_type(&mtype);
        return QStringLiteral("{%1: %2}").arg(quoteDuckDbJsonString(memberName), valTok);
    }

    bool ok = false;
    const QString scalarStr = formatDuckDbScalarValue(ltype, kind, data, row, ok);
    if (ok)
        return quoteDuckDbJsonString(scalarStr);
    return quoteDuckDbJsonString(QStringLiteral("(%1)").arg(formatDuckDbLogicalTypeName(ltype, depth + 1)));
}

inline QString formatDuckDbComplexCell(duckdb_logical_type ltype, duckdb_vector vector, idx_t row,
                                       int maxCell, bool &cellTruncated, int depth = 0) {
    if (!ltype || !vector)
        return {};
    const duckdb_type kind = duckdb_get_type_id(ltype);
    const auto *data = duckdb_vector_get_data(vector);
    if (kind == DUCKDB_TYPE_UUID) {
        const auto h = readVecValue<duckdb_hugeint>(data, row);
        return formatDuckDbUuidParts(h.lower, h.upper);
    }
    if (kind == DUCKDB_TYPE_BIT) {
        auto s = readVecValue<duckdb_string_t>(data, row);
        const uint32_t rawLen = duckdb_string_t_length(s);
        const auto *bytes = reinterpret_cast<const uint8_t *>(duckdb_string_t_data(&s));
        return formatDuckDbBitstringBytes(bytes, size_t(rawLen));
    }
    if (kind == DUCKDB_TYPE_ENUM) {
        uint32_t idx = 0;
        switch (duckdb_enum_internal_type(ltype)) {
        case DUCKDB_TYPE_UTINYINT: idx = readVecValue<uint8_t>(data, row); break;
        case DUCKDB_TYPE_USMALLINT: idx = readVecValue<uint16_t>(data, row); break;
        case DUCKDB_TYPE_UINTEGER: idx = readVecValue<uint32_t>(data, row); break;
        default: return QStringLiteral("<ENUM>");
        }
        char *label = duckdb_enum_dictionary_value(ltype, idx_t(idx));
        const QString out = label ? QString::fromUtf8(label) : QString::number(idx);
        if (label) duckdb_free(label);
        return out;
    }
    if (kind == DUCKDB_TYPE_LIST || kind == DUCKDB_TYPE_ARRAY ||
        kind == DUCKDB_TYPE_STRUCT || kind == DUCKDB_TYPE_MAP || kind == DUCKDB_TYPE_UNION) {
        QString out = formatDuckDbValueAsJsonToken(ltype, vector, row, maxCell, cellTruncated, depth);
        if (int(out.size()) > maxCell) {
            cellTruncated = true;
            out.truncate(maxCell);
        }
        return out;
    }
    bool ok = false;
    const QString scalarStr = formatDuckDbScalarValue(ltype, kind, data, row, ok);
    if (ok) {
        if (int(scalarStr.size()) > maxCell) {
            cellTruncated = true;
            return scalarStr.left(maxCell);
        }
        return scalarStr;
    }
    return QStringLiteral("(%1)").arg(formatDuckDbLogicalTypeName(ltype, depth + 1));
}

#endif // DUCKDB_C_API

} // namespace quesail::duckdb_fmt
