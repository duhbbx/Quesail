// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "routine_dameng_types.hpp"

#include "../dialects/ext/oracle_collection.hpp"
#include "../routine/routine_internal.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <set>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace quesail::sql::compiler {
namespace {

std::string toAsciiUpper(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (unsigned char ch : text)
        out.push_back(static_cast<char>(std::toupper(ch)));
    return out;
}

bool startsWithAscii(std::string_view text, std::string_view prefix) {
    return text.size() >= prefix.size() && text.compare(0, prefix.size(), prefix) == 0;
}

std::string joinQualified(const std::vector<std::string> &parts) {
    std::string out;
    for (std::size_t i = 0; i < parts.size(); ++i) {
        if (i > 0)
            out.push_back('.');
        out += parts[i];
    }
    return out;
}

bool isKnownDamengBuiltinType(const std::vector<std::string> &name) {
    if (name.empty())
        return true;
    if (oracleSystemCollection(name) != nullptr)
        return true;
    if (name.size() == 1) {
        const std::string upper = toAsciiUpper(name.front());
        static const std::unordered_set<std::string> kBuiltins = {
            "BOOLEAN", "BOOL", "PLS_INTEGER", "BINARY_INTEGER", "SIMPLE_INTEGER",
            "SIMPLE_FLOAT", "SIMPLE_DOUBLE", "NATURAL", "NATURALN", "POSITIVE",
            "POSITIVEN", "SIGNTYPE", "STRING", "LONG", "IMAGE", "BFILE", "ROWID",
            "UROWID", "SYS_REFCURSOR", "REFCURSOR", "CURSOR", "XMLTYPE", "XML",
            "JSON", "JSONB", "ANYDATA", "ANYTYPE", "ANYDATASET", "URITYPE",
            "HTTPURITYPE", "DBURITYPE", "XDBURITYPE", "SDO_GEOMETRY", "ST_GEOMETRY",
            "ST_POINT", "ST_LINESTRING", "ST_POLYGON", "ST_MULTIPOINT",
            "ST_MULTILINESTRING", "ST_MULTIPOLYGON", "ST_GEOMETRYCOLLECTION",
            "ST_GEOMCOLLECTION", "EXCEPTION", "RECORD", "TABLE", "VARRAY", "OBJECT",
            "SYS_GUID", "GUID", "UUID", "MONEY", "SMALLMONEY", "BINARY_FLOAT",
            "BINARY_DOUBLE", "FLOAT4", "FLOAT8", "BYTE", "TINYINT", "SMALLINT",
            "INT", "INTEGER", "BIGINT", "BIT", "NUMBER", "NUMERIC", "DECIMAL",
            "DEC", "FLOAT", "DOUBLE", "REAL", "CHAR", "CHARACTER", "NCHAR",
            "VARCHAR", "VARCHAR2", "NVARCHAR", "NVARCHAR2", "TEXT", "CLOB",
            "NCLOB", "BLOB", "RAW", "BINARY", "VARBINARY", "DATE", "TIME",
            "DATETIME", "TIMESTAMP", "INTERVAL", "DOUBLE PRECISION", "LONG VARCHAR",
            "LONG VARBINARY", "CHARACTER VARYING", "NATIONAL CHARACTER",
            "NATIONAL CHAR", "NATIONAL CHARACTER VARYING", "TIME WITH TIME ZONE",
            "TIMESTAMP WITH TIME ZONE", "TIMESTAMP WITH LOCAL TIME ZONE"
        };
        return kBuiltins.count(upper) > 0;
    }
    if (name.size() == 2) {
        const std::string qualifier = toAsciiUpper(name.front());
        return qualifier == "SYS" || qualifier == "PUBLIC" || qualifier == "STANDARD" ||
               startsWithAscii(qualifier, "DBMS_") || startsWithAscii(qualifier, "UTL_") ||
               startsWithAscii(qualifier, "CTX_") || startsWithAscii(qualifier, "SDO_") ||
               startsWithAscii(qualifier, "DMGEO");
    }
    return false;
}

} // namespace

void validateDamengRoutineDeclaredTypes(
    const RoutineCompilation &out,
    const CatalogSnapshot *catalog,
    const NameResolutionContext &names,
    bool completionAt,
    const std::function<void(Diagnostic)> &report) {
    if (completionAt || !catalog || !catalog->current())
        return;

    std::unordered_set<std::string> localTypes;
    for (const auto &rec : out.model.oracleRecordTypes) {
        if (!rec.name.empty())
            localTypes.insert(toAsciiUpper(rec.name));
    }
    for (const auto &coll : out.model.oracleCollectionTypes) {
        if (!coll.name.empty())
            localTypes.insert(toAsciiUpper(coll.name));
    }
    for (const auto &rc : out.model.oracleRefCursorTypes) {
        if (!rc.name.empty())
            localTypes.insert(toAsciiUpper(rc.name));
    }

    std::string enclosingPackageUpper;
    if (out.model.oraclePackageBody && !out.model.decl.name.empty())
        enclosingPackageUpper = toAsciiUpper(out.model.decl.name.back());

    const std::string activeSchemaUpper = toAsciiUpper(names.schema);

    std::set<std::string> catalogTypesBySchemaName;
    std::set<std::string> catalogPackagesBySchemaName;
    bool loadedCatalogTypes = false;
    bool loadedCatalogPackages = false;

    const auto ensureCatalogTypes = [&] {
        if (loadedCatalogTypes)
            return;
        loadedCatalogTypes = true;
        const auto objects = catalog->matchingObjects(names, CatalogObjectKind::Type, 512, {});
        for (const auto &obj : objects) {
            catalogTypesBySchemaName.insert(
                toAsciiUpper(obj.schema) + "|" + toAsciiUpper(obj.name));
        }
    };

    const auto ensureCatalogPackages = [&] {
        if (loadedCatalogPackages)
            return;
        loadedCatalogPackages = true;
        const auto objects = catalog->matchingObjects(names, CatalogObjectKind::Package, 512, {});
        for (const auto &obj : objects) {
            catalogPackagesBySchemaName.insert(
                toAsciiUpper(obj.schema) + "|" + toAsciiUpper(obj.name));
        }
    };

    const auto isCatalogTypeOrPackage = [&](const std::vector<std::string> &name) -> bool {
        if (name.size() >= 3)
            return true;
        if (name.size() == 2) {
            const std::string firstUpper = toAsciiUpper(name[0]);
            const std::string secondUpper = toAsciiUpper(name[1]);
            if (!enclosingPackageUpper.empty() && firstUpper == enclosingPackageUpper)
                return true;
            ensureCatalogPackages();
            if (catalogPackagesBySchemaName.count(activeSchemaUpper + "|" + firstUpper) > 0)
                return true;
            ensureCatalogTypes();
            if (catalogTypesBySchemaName.count(firstUpper + "|" + secondUpper) > 0)
                return true;
            return catalog->findOracleSynonym(names, name).has_value();
        }
        const std::string targetUpper = toAsciiUpper(name.front());
        ensureCatalogTypes();
        if (catalogTypesBySchemaName.count(activeSchemaUpper + "|" + targetUpper) > 0 ||
            catalogTypesBySchemaName.count("PUBLIC|" + targetUpper) > 0 ||
            catalogTypesBySchemaName.count("SYS|" + targetUpper) > 0) {
            return true;
        }
        return catalog->findOracleSynonym(names, name).has_value();
    };

    std::unordered_set<std::size_t> reportedOffsets;
    const auto checkTypeSpec = [&](const BasicTypeSpec<std::vector<std::string>> &syntax, TypeUse use) {
        if (syntax.name.empty() || syntax.anchor != TypeAnchor::None)
            return;
        if (reportedOffsets.count(syntax.origin.begin) > 0)
            return;
        const auto resolved = resolveDeclaredType(
            syntax, DialectProfile{out.model.dialect, out.model.decl.extension}, use);
        if (!resolved.error.empty() || resolved.type.family != TypeFamily::Unknown)
            return;
        if (isKnownDamengBuiltinType(syntax.name))
            return;
        if (syntax.name.size() == 1 && localTypes.count(toAsciiUpper(syntax.name.front())) > 0)
            return;
        if (isCatalogTypeOrPackage(syntax.name))
            return;
        if (!catalog->tableLookupComplete(names, syntax.name))
            return;
        reportedOffsets.insert(syntax.origin.begin);
        report({DiagnosticCode::InvalidQueryShape, syntax.origin,
                "unknown Dameng type or base class: " + joinQualified(syntax.name)});
    };

    for (std::size_t i = 1; i < out.model.symbols.size(); ++i) {
        const auto &sym = out.model.symbols[i];
        if (sym.oracleRecordType || sym.oracleCollectionType || sym.oracleRefCursorType ||
            sym.oracleCursorRowType || sym.typeCursor || sym.mariaDbRowType || sym.record) {
            continue;
        }
        checkTypeSpec(sym.type, sym.kind == SymbolKind::Parameter ? TypeUse::Signature : TypeUse::Declaration);
    }
    if (out.model.function && !out.model.resultTypeSource && !out.model.result.name.empty())
        checkTypeSpec(out.model.result, TypeUse::Signature);
    for (const auto &rec : out.model.oracleRecordTypes) {
        for (const auto &field : rec.fields) {
            if (field.recordType || field.collectionType || field.typeCursor)
                continue;
            checkTypeSpec(field.type, TypeUse::Declaration);
        }
    }
    for (const auto &coll : out.model.oracleCollectionTypes) {
        if (!coll.elementRecord && !coll.elementCollection && !coll.elementCursor)
            checkTypeSpec(coll.element, TypeUse::Declaration);
        if (coll.index)
            checkTypeSpec(*coll.index, TypeUse::Declaration);
    }
    if (out.model.oraclePackageBody) {
        for (const auto &decl : out.model.oraclePackageBody->declarations) {
            const auto *member = std::get_if<OraclePackageMember>(&decl);
            if (!member || !member->function || member->resultTypeSource || member->result.name.empty())
                continue;
            checkTypeSpec(member->result, TypeUse::Signature);
        }
    }
}

} // namespace quesail::sql::compiler
