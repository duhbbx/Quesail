// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "json_mini.hpp"
#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

namespace quesail::duckdb_fmt_std {

inline std::string formatUuidParts(uint64_t lower, int64_t upper) {
    const uint64_t hi = uint64_t(upper) ^ (uint64_t(1) << 63);
    const uint64_t lo = lower;
    char buf[40];
    std::snprintf(buf, sizeof(buf), "%08x-%04x-%04x-%04x-%012llx",
                  unsigned((hi >> 32) & 0xFFFFFFFFu),
                  unsigned((hi >> 16) & 0xFFFFu),
                  unsigned(hi & 0xFFFFu),
                  unsigned((lo >> 48) & 0xFFFFu),
                  static_cast<unsigned long long>(lo & 0x0000FFFFFFFFFFFFULL));
    return std::string(buf);
}

inline std::string formatBitstringBytes(const uint8_t *bytes, size_t len) {
    if (!bytes || len <= 1) return {};
    const uint8_t padding = bytes[0];
    const size_t dataBits = (len - 1) * 8;
    if (padding >= dataBits) return {};
    std::string out;
    out.reserve(dataBits - padding);
    for (size_t bitIdx = size_t(padding); bitIdx < dataBits; ++bitIdx) {
        const size_t bytePos = 1 + (bitIdx / 8);
        const int shift = 7 - int(bitIdx % 8);
        out.push_back(((bytes[bytePos] >> shift) & 1u) ? '1' : '0');
    }
    return out;
}

inline std::string quoteJsonString(const std::string &s) {
    std::string out;
    out.reserve(s.size() + 2);
    quesail::json_mini::appendJsonEscaped(out, s);
    return out;
}

inline std::string trimAscii(const std::string &s) {
    size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

inline bool containsCaseInsensitive(const std::string &hay, const char *needle) {
    const size_t nlen = std::strlen(needle);
    if (nlen == 0) return true;
    if (hay.size() < nlen) return false;
    for (size_t i = 0; i + nlen <= hay.size(); ++i) {
        size_t j = 0;
        while (j < nlen && std::tolower(static_cast<unsigned char>(hay[i + j])) ==
                               std::tolower(static_cast<unsigned char>(needle[j]))) {
            ++j;
        }
        if (j == nlen) return true;
    }
    return false;
}

#ifdef DUCKDB_C_API

template <typename T>
inline T readVecValue(const void *data, idx_t row) {
    T v{};
    std::memcpy(&v, static_cast<const char *>(data) + sizeof(T) * row, sizeof(T));
    return v;
}

inline std::string formatLogicalTypeName(duckdb_logical_type ltype, int depth = 0) {
    if (!ltype || depth > 8) return {};
    if (char *alias = duckdb_logical_type_get_alias(ltype)) {
        const std::string aliasStr = trimAscii(alias);
        duckdb_free(alias);
        if (!aliasStr.empty()) return aliasStr;
    }
    const duckdb_type kind = duckdb_get_type_id(ltype);
    switch (kind) {
    case DUCKDB_TYPE_BOOLEAN: return "BOOLEAN";
    case DUCKDB_TYPE_TINYINT: return "TINYINT";
    case DUCKDB_TYPE_SMALLINT: return "SMALLINT";
    case DUCKDB_TYPE_INTEGER: return "INTEGER";
    case DUCKDB_TYPE_BIGINT: return "BIGINT";
    case DUCKDB_TYPE_UTINYINT: return "UTINYINT";
    case DUCKDB_TYPE_USMALLINT: return "USMALLINT";
    case DUCKDB_TYPE_UINTEGER: return "UINTEGER";
    case DUCKDB_TYPE_UBIGINT: return "UBIGINT";
    case DUCKDB_TYPE_HUGEINT: return "HUGEINT";
    case DUCKDB_TYPE_UHUGEINT: return "UHUGEINT";
    case DUCKDB_TYPE_FLOAT: return "FLOAT";
    case DUCKDB_TYPE_DOUBLE: return "DOUBLE";
    case DUCKDB_TYPE_DATE: return "DATE";
    case DUCKDB_TYPE_TIME: return "TIME";
    case DUCKDB_TYPE_TIME_TZ: return "TIME WITH TIME ZONE";
    case DUCKDB_TYPE_TIMESTAMP: return "TIMESTAMP";
    case DUCKDB_TYPE_TIMESTAMP_TZ: return "TIMESTAMP WITH TIME ZONE";
    case DUCKDB_TYPE_TIMESTAMP_S: return "TIMESTAMP_S";
    case DUCKDB_TYPE_TIMESTAMP_MS: return "TIMESTAMP_MS";
    case DUCKDB_TYPE_TIMESTAMP_NS: return "TIMESTAMP_NS";
    case DUCKDB_TYPE_INTERVAL: return "INTERVAL";
    case DUCKDB_TYPE_VARCHAR: return "VARCHAR";
    case DUCKDB_TYPE_BLOB: return "BLOB";
    case DUCKDB_TYPE_UUID: return "UUID";
    case DUCKDB_TYPE_BIT: return "BIT";
    case DUCKDB_TYPE_ENUM: return "ENUM";
    case DUCKDB_TYPE_DECIMAL:
        return "DECIMAL(" + std::to_string(unsigned(duckdb_decimal_width(ltype))) + "," +
               std::to_string(unsigned(duckdb_decimal_scale(ltype))) + ")";
    case DUCKDB_TYPE_LIST: {
        duckdb_logical_type child = duckdb_list_type_child_type(ltype);
        const std::string inner = formatLogicalTypeName(child, depth + 1);
        duckdb_destroy_logical_type(&child);
        return "LIST<" + (inner.empty() ? std::string("ANY") : inner) + ">";
    }
    case DUCKDB_TYPE_ARRAY: {
        duckdb_logical_type child = duckdb_array_type_child_type(ltype);
        const std::string inner = formatLogicalTypeName(child, depth + 1);
        const idx_t sz = duckdb_array_type_array_size(ltype);
        duckdb_destroy_logical_type(&child);
        return "ARRAY<" + (inner.empty() ? std::string("ANY") : inner) + ">[" + std::to_string(static_cast<unsigned long long>(sz)) + "]";
    }
    case DUCKDB_TYPE_MAP: {
        duckdb_logical_type kType = duckdb_map_type_key_type(ltype);
        duckdb_logical_type vType = duckdb_map_type_value_type(ltype);
        const std::string kName = formatLogicalTypeName(kType, depth + 1);
        const std::string vName = formatLogicalTypeName(vType, depth + 1);
        duckdb_destroy_logical_type(&kType);
        duckdb_destroy_logical_type(&vType);
        return "MAP<" + (kName.empty() ? std::string("ANY") : kName) + ", " +
               (vName.empty() ? std::string("ANY") : vName) + ">";
    }
    case DUCKDB_TYPE_STRUCT: {
        const idx_t count = duckdb_struct_type_child_count(ltype);
        std::string out = "STRUCT(";
        for (idx_t i = 0; i < count && i < 64; ++i) {
            if (i > 0) out += ", ";
            char *cname = duckdb_struct_type_child_name(ltype, i);
            const std::string fname = cname ? std::string(cname) : std::to_string(static_cast<unsigned long long>(i));
            if (cname) duckdb_free(cname);
            duckdb_logical_type ctype = duckdb_struct_type_child_type(ltype, i);
            const std::string ftype = formatLogicalTypeName(ctype, depth + 1);
            duckdb_destroy_logical_type(&ctype);
            out += fname + " " + (ftype.empty() ? std::string("ANY") : ftype);
        }
        out.push_back(')');
        return out;
    }
    case DUCKDB_TYPE_UNION: {
        const idx_t count = duckdb_union_type_member_count(ltype);
        std::string out = "UNION(";
        for (idx_t i = 0; i < count && i < 64; ++i) {
            if (i > 0) out += ", ";
            char *mname = duckdb_union_type_member_name(ltype, i);
            const std::string name = mname ? std::string(mname) : std::to_string(static_cast<unsigned long long>(i));
            if (mname) duckdb_free(mname);
            duckdb_logical_type mtype = duckdb_union_type_member_type(ltype, i);
            const std::string type = formatLogicalTypeName(mtype, depth + 1);
            duckdb_destroy_logical_type(&mtype);
            out += name + " " + (type.empty() ? std::string("ANY") : type);
        }
        out.push_back(')');
        return out;
    }
    default:
        return "VARCHAR";
    }
}

inline std::string formatScalarValue(duckdb_logical_type ltype, duckdb_type kind, const void *data, idx_t row, bool &ok) {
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
    default: ok = false; return {};
    }
    if (!val) { ok = false; return {}; }
    char *text = duckdb_get_varchar(val);
    duckdb_destroy_value(&val);
    if (!text) return {};
    std::string out(text);
    duckdb_free(text);
    return out;
}

inline std::string formatValueAsJsonToken(duckdb_logical_type ltype, duckdb_vector vector, idx_t row,
                                          size_t maxCell, bool &cellTruncated, int depth) {
    if (!ltype || !vector) return "null";
    if (depth > 16) { cellTruncated = true; return "\"...\""; }
    const auto *validity = duckdb_vector_get_validity(vector);
    if (validity && !duckdb_validity_row_is_valid(const_cast<uint64_t *>(validity), row))
        return "null";

    const duckdb_type kind = duckdb_get_type_id(ltype);
    const auto *data = duckdb_vector_get_data(vector);

    if (kind == DUCKDB_TYPE_VARCHAR) {
        auto s = readVecValue<duckdb_string_t>(data, row);
        const uint32_t rawLen = duckdb_string_t_length(s);
        const size_t take = std::min<size_t>(rawLen, maxCell);
        if (rawLen > take) cellTruncated = true;
        return quoteJsonString(std::string(duckdb_string_t_data(&s), take));
    }
    if (kind == DUCKDB_TYPE_BLOB) {
        auto s = readVecValue<duckdb_string_t>(data, row);
        const uint32_t rawLen = duckdb_string_t_length(s);
        const size_t take = std::min<size_t>(rawLen, maxCell);
        if (rawLen > take) cellTruncated = true;
        const auto *bytes = reinterpret_cast<const unsigned char *>(duckdb_string_t_data(&s));
        std::string hex = "\\x";
        hex.reserve(2 + take * 2);
        static constexpr char kHex[] = "0123456789abcdef";
        for (size_t i = 0; i < take; ++i) {
            hex.push_back(kHex[(bytes[i] >> 4) & 0xFu]);
            hex.push_back(kHex[bytes[i] & 0xFu]);
        }
        return quoteJsonString(hex);
    }
    if (kind == DUCKDB_TYPE_UUID) {
        const auto h = readVecValue<duckdb_hugeint>(data, row);
        return quoteJsonString(formatUuidParts(h.lower, h.upper));
    }
    if (kind == DUCKDB_TYPE_BIT) {
        auto s = readVecValue<duckdb_string_t>(data, row);
        const uint32_t rawLen = duckdb_string_t_length(s);
        const auto *bytes = reinterpret_cast<const uint8_t *>(duckdb_string_t_data(&s));
        return quoteJsonString(formatBitstringBytes(bytes, size_t(rawLen)));
    }
    if (kind == DUCKDB_TYPE_ENUM) {
        uint32_t idx = 0;
        switch (duckdb_enum_internal_type(ltype)) {
        case DUCKDB_TYPE_UTINYINT: idx = readVecValue<uint8_t>(data, row); break;
        case DUCKDB_TYPE_USMALLINT: idx = readVecValue<uint16_t>(data, row); break;
        case DUCKDB_TYPE_UINTEGER: idx = readVecValue<uint32_t>(data, row); break;
        default: return "\"<ENUM>\"";
        }
        char *label = duckdb_enum_dictionary_value(ltype, idx_t(idx));
        const std::string out = label ? std::string(label) : std::to_string(idx);
        if (label) duckdb_free(label);
        return quoteJsonString(out);
    }
    if (kind == DUCKDB_TYPE_BOOLEAN) return readVecValue<bool>(data, row) ? "true" : "false";
    if (kind == DUCKDB_TYPE_TINYINT || kind == DUCKDB_TYPE_SMALLINT || kind == DUCKDB_TYPE_INTEGER ||
        kind == DUCKDB_TYPE_BIGINT || kind == DUCKDB_TYPE_UTINYINT || kind == DUCKDB_TYPE_USMALLINT ||
        kind == DUCKDB_TYPE_UINTEGER || kind == DUCKDB_TYPE_UBIGINT || kind == DUCKDB_TYPE_HUGEINT ||
        kind == DUCKDB_TYPE_UHUGEINT || kind == DUCKDB_TYPE_DECIMAL) {
        bool ok = false;
        const std::string s = formatScalarValue(ltype, kind, data, row, ok);
        return ok ? s : "null";
    }
    if (kind == DUCKDB_TYPE_FLOAT || kind == DUCKDB_TYPE_DOUBLE) {
        bool ok = false;
        const std::string s = formatScalarValue(ltype, kind, data, row, ok);
        if (!ok) return "null";
        if (s == "nan" || s == "NaN" || containsCaseInsensitive(s, "inf")) return quoteJsonString(s);
        return s;
    }
    if (kind == DUCKDB_TYPE_LIST) {
        const auto entry = readVecValue<duckdb_list_entry>(data, row);
        duckdb_vector childVec = duckdb_list_vector_get_child(vector);
        duckdb_logical_type childType = duckdb_list_type_child_type(ltype);
        std::string out = "[";
        for (idx_t i = 0; i < entry.length; ++i) {
            if (i > 0) out += ", ";
            if (out.size() >= maxCell) { cellTruncated = true; out += "..."; break; }
            out += formatValueAsJsonToken(childType, childVec, entry.offset + i, maxCell, cellTruncated, depth + 1);
        }
        out.push_back(']');
        duckdb_destroy_logical_type(&childType);
        return out;
    }
    if (kind == DUCKDB_TYPE_ARRAY) {
        const idx_t arrSize = duckdb_array_type_array_size(ltype);
        duckdb_vector childVec = duckdb_array_vector_get_child(vector);
        duckdb_logical_type childType = duckdb_array_type_child_type(ltype);
        const idx_t baseOffset = row * arrSize;
        std::string out = "[";
        for (idx_t i = 0; i < arrSize; ++i) {
            if (i > 0) out += ", ";
            if (out.size() >= maxCell) { cellTruncated = true; out += "..."; break; }
            out += formatValueAsJsonToken(childType, childVec, baseOffset + i, maxCell, cellTruncated, depth + 1);
        }
        out.push_back(']');
        duckdb_destroy_logical_type(&childType);
        return out;
    }
    if (kind == DUCKDB_TYPE_STRUCT) {
        const idx_t childCount = duckdb_struct_type_child_count(ltype);
        std::string out = "{";
        for (idx_t i = 0; i < childCount; ++i) {
            if (i > 0) out += ", ";
            if (out.size() >= maxCell) { cellTruncated = true; out += "..."; break; }
            char *cname = duckdb_struct_type_child_name(ltype, i);
            const std::string key = cname ? std::string(cname) : std::to_string(static_cast<unsigned long long>(i));
            if (cname) duckdb_free(cname);
            duckdb_logical_type ctype = duckdb_struct_type_child_type(ltype, i);
            duckdb_vector cvec = duckdb_struct_vector_get_child(vector, i);
            out += quoteJsonString(key) + ": " +
                   formatValueAsJsonToken(ctype, cvec, row, maxCell, cellTruncated, depth + 1);
            duckdb_destroy_logical_type(&ctype);
        }
        out.push_back('}');
        return out;
    }
    if (kind == DUCKDB_TYPE_MAP) {
        const auto entry = readVecValue<duckdb_list_entry>(data, row);
        duckdb_vector listChildVec = duckdb_list_vector_get_child(vector);
        duckdb_vector keyVec = duckdb_struct_vector_get_child(listChildVec, 0);
        duckdb_vector valVec = duckdb_struct_vector_get_child(listChildVec, 1);
        duckdb_logical_type keyType = duckdb_map_type_key_type(ltype);
        duckdb_logical_type valType = duckdb_map_type_value_type(ltype);
        std::string out = "{";
        for (idx_t i = 0; i < entry.length; ++i) {
            if (i > 0) out += ", ";
            if (out.size() >= maxCell) { cellTruncated = true; out += "..."; break; }
            std::string kTok = formatValueAsJsonToken(keyType, keyVec, entry.offset + i, maxCell, cellTruncated, depth + 1);
            if (kTok.empty() || kTok.front() != '"') kTok = quoteJsonString(kTok);
            out += kTok + ": " +
                   formatValueAsJsonToken(valType, valVec, entry.offset + i, maxCell, cellTruncated, depth + 1);
        }
        out.push_back('}');
        duckdb_destroy_logical_type(&keyType);
        duckdb_destroy_logical_type(&valType);
        return out;
    }
    if (kind == DUCKDB_TYPE_UNION) {
        duckdb_vector tagVec = duckdb_struct_vector_get_child(vector, 0);
        const auto *tagData = duckdb_vector_get_data(tagVec);
        const uint8_t tag = tagData ? readVecValue<uint8_t>(tagData, row) : 0;
        const idx_t memberCount = duckdb_union_type_member_count(ltype);
        if (idx_t(tag) >= memberCount) return "null";
        char *mname = duckdb_union_type_member_name(ltype, idx_t(tag));
        const std::string memberName = mname ? std::string(mname) : std::to_string(tag);
        if (mname) duckdb_free(mname);
        duckdb_logical_type mtype = duckdb_union_type_member_type(ltype, idx_t(tag));
        duckdb_vector mvec = duckdb_struct_vector_get_child(vector, idx_t(tag) + 1);
        const std::string valTok = formatValueAsJsonToken(mtype, mvec, row, maxCell, cellTruncated, depth + 1);
        duckdb_destroy_logical_type(&mtype);
        return "{" + quoteJsonString(memberName) + ": " + valTok + "}";
    }
    bool ok = false;
    const std::string scalarStr = formatScalarValue(ltype, kind, data, row, ok);
    if (ok) return quoteJsonString(scalarStr);
    return quoteJsonString("(" + formatLogicalTypeName(ltype, depth + 1) + ")");
}

inline std::string formatComplexCell(duckdb_logical_type ltype, duckdb_vector vector, idx_t row,
                                     size_t maxCell, bool &cellTruncated, int depth = 0) {
    if (!ltype || !vector) return {};
    const duckdb_type kind = duckdb_get_type_id(ltype);
    const auto *data = duckdb_vector_get_data(vector);
    if (kind == DUCKDB_TYPE_UUID) {
        const auto h = readVecValue<duckdb_hugeint>(data, row);
        return formatUuidParts(h.lower, h.upper);
    }
    if (kind == DUCKDB_TYPE_BIT) {
        auto s = readVecValue<duckdb_string_t>(data, row);
        const uint32_t rawLen = duckdb_string_t_length(s);
        return formatBitstringBytes(reinterpret_cast<const uint8_t *>(duckdb_string_t_data(&s)), size_t(rawLen));
    }
    if (kind == DUCKDB_TYPE_ENUM) {
        uint32_t idx = 0;
        switch (duckdb_enum_internal_type(ltype)) {
        case DUCKDB_TYPE_UTINYINT: idx = readVecValue<uint8_t>(data, row); break;
        case DUCKDB_TYPE_USMALLINT: idx = readVecValue<uint16_t>(data, row); break;
        case DUCKDB_TYPE_UINTEGER: idx = readVecValue<uint32_t>(data, row); break;
        default: return "<ENUM>";
        }
        char *label = duckdb_enum_dictionary_value(ltype, idx_t(idx));
        const std::string out = label ? std::string(label) : std::to_string(idx);
        if (label) duckdb_free(label);
        return out;
    }
    if (kind == DUCKDB_TYPE_LIST || kind == DUCKDB_TYPE_ARRAY ||
        kind == DUCKDB_TYPE_STRUCT || kind == DUCKDB_TYPE_MAP || kind == DUCKDB_TYPE_UNION) {
        std::string out = formatValueAsJsonToken(ltype, vector, row, maxCell, cellTruncated, depth);
        if (out.size() > maxCell) { cellTruncated = true; out.resize(maxCell); }
        return out;
    }
    bool ok = false;
    const std::string s = formatScalarValue(ltype, kind, data, row, ok);
    if (ok) {
        if (s.size() > maxCell) { cellTruncated = true; return s.substr(0, maxCell); }
        return s;
    }
    return "(" + formatLogicalTypeName(ltype, depth + 1) + ")";
}

#endif // DUCKDB_C_API

} // namespace quesail::duckdb_fmt_std
