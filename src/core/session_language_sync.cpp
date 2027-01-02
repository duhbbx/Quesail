// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/session_language_sync.hpp"

#include "quesail/metadata_cache.hpp"
#include "quesail/sql/compiler/types.hpp"

#include <QRegularExpression>
#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace quesail {
namespace {

constexpr int kMaxExtensions = 200;
constexpr std::size_t kMaxExtensionTypeFacts = 512;

QueryLimits probeLimits() {
    QueryLimits lim;
    lim.maxRows = kMaxExtensions;
    lim.maxBytes = 65536;
    lim.maxCellBytes = 4096;
    return lim;
}

bool isMysqlModeFamily(DatabaseKind kind) noexcept {
    return isMySqlFamily(kind) || usesStandardMySqlDialect(kind) ||
           kind == DatabaseKind::OceanBase || kind == DatabaseKind::PolarDbMySql ||
           kind == DatabaseKind::PolarDbXStandard || kind == DatabaseKind::GreatSql ||
           kind == DatabaseKind::Doris || kind == DatabaseKind::StarRocks ||
           kind == DatabaseKind::TiDB;
}

void putOptBool(QVariantMap &m, const char *key, const std::optional<bool> &v) {
    if (v.has_value())
        m.insert(QLatin1String(key), *v);
}

std::optional<bool> getOptBool(const QVariantMap &m, const char *key) {
    const QLatin1String k(key);
    if (!m.contains(k))
        return std::nullopt;
    return m.value(k).toBool();
}

void addOpaqueType(MetadataSnapshot &snapshot, const char *typeName) {
    const std::string key(typeName);
    if (snapshot.typeFacts.size() >= kMaxExtensionTypeFacts || snapshot.typeFacts.count(key) > 0)
        return;
    sql::compiler::SqlType t;
    t.family = sql::compiler::TypeFamily::Unknown;
    t.opaqueName.push_back(key);
    snapshot.typeFacts.emplace(key, std::move(t));
}

} // namespace

bool SessionLanguageState::hasAny() const noexcept {
    return !mysqlSqlMode.isEmpty() ||
           mysqlAnsiQuotes.has_value() ||
           mysqlNoBackslashEscapes.has_value() ||
           mysqlPipesAsConcat.has_value() ||
           mysqlIgnoreSpace.has_value() ||
           mysqlNoUnsignedSubtraction.has_value() ||
           mariaDbStrictMode.has_value() ||
           sqlServerQuotedIdentifier.has_value() ||
           sqlServerAnsiNulls.has_value() ||
           sqlServerCompatibilityLevel.has_value() ||
           openGaussMode.has_value() ||
           damengCompatibleMode.has_value() ||
           !installedExtensions.isEmpty();
}

bool SessionLanguageState::operator==(const SessionLanguageState &other) const {
    return mysqlSqlMode == other.mysqlSqlMode &&
           mysqlAnsiQuotes == other.mysqlAnsiQuotes &&
           mysqlNoBackslashEscapes == other.mysqlNoBackslashEscapes &&
           mysqlPipesAsConcat == other.mysqlPipesAsConcat &&
           mysqlIgnoreSpace == other.mysqlIgnoreSpace &&
           mysqlNoUnsignedSubtraction == other.mysqlNoUnsignedSubtraction &&
           mariaDbStrictMode == other.mariaDbStrictMode &&
           sqlServerQuotedIdentifier == other.sqlServerQuotedIdentifier &&
           sqlServerAnsiNulls == other.sqlServerAnsiNulls &&
           sqlServerCompatibilityLevel == other.sqlServerCompatibilityLevel &&
           openGaussMode == other.openGaussMode &&
           damengCompatibleMode == other.damengCompatibleMode &&
           installedExtensions == other.installedExtensions;
}

void parseMysqlSqlModeInto(const QString &sqlMode, DatabaseKind kind, SessionLanguageState &out) {
    out.mysqlSqlMode = sqlMode.trimmed();
    bool ansiQuotes = false;
    bool noBackslash = false;
    bool pipesAsConcat = false;
    bool ignoreSpace = false;
    bool noUnsignedSub = false;
    bool strictMode = false;

    const QStringList parts = out.mysqlSqlMode.split(QLatin1Char(','), Qt::SkipEmptyParts);
    for (int i = 0; i < int(parts.size()); ++i) {
        const QString token = parts.at(i).trimmed().toUpper();
        if (token == QLatin1String("ANSI")) {
            ansiQuotes = true;
            pipesAsConcat = true;
            ignoreSpace = true;
        } else if (token == QLatin1String("ANSI_QUOTES")) {
            ansiQuotes = true;
        } else if (token == QLatin1String("NO_BACKSLASH_ESCAPES")) {
            noBackslash = true;
        } else if (token == QLatin1String("PIPES_AS_CONCAT")) {
            pipesAsConcat = true;
        } else if (token == QLatin1String("IGNORE_SPACE")) {
            ignoreSpace = true;
        } else if (token == QLatin1String("NO_UNSIGNED_SUBTRACTION")) {
            noUnsignedSub = true;
        } else if (token == QLatin1String("STRICT_TRANS_TABLES") ||
                   token == QLatin1String("STRICT_ALL_TABLES")) {
            strictMode = true;
        }
    }

    out.mysqlAnsiQuotes = ansiQuotes;
    out.mysqlNoBackslashEscapes = noBackslash;
    out.mysqlPipesAsConcat = pipesAsConcat;
    out.mysqlIgnoreSpace = ignoreSpace;
    out.mysqlNoUnsignedSubtraction = noUnsignedSub;
    if (kind == DatabaseKind::MariaDB)
        out.mariaDbStrictMode = strictMode;
}

void parseSqlServerSessionOptionsInto(int optionsBitmask, SessionLanguageState &out) {
    out.sqlServerAnsiNulls = (optionsBitmask & 32) != 0;
    out.sqlServerQuotedIdentifier = (optionsBitmask & 256) != 0;
}

void parseDamengCompatibleModeInto(const QString &raw, SessionLanguageState &out) {
    bool ok = false;
    const int mode = raw.trimmed().toInt(&ok);
    if (ok && mode >= 0 && mode <= 16)
        out.damengCompatibleMode = mode;
}

bool statementMayChangeSessionLanguageState(DatabaseKind kind, const QString &sql) {
    if (sql.trimmed().isEmpty())
        return false;
    static const QRegularExpression kMysqlRx(
        QStringLiteral("\\bSET\\b[^;]{0,80}\\b(sql_mode|SESSION|GLOBAL)\\b"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression kSqlServerRx(
        QStringLiteral("\\bSET\\s+(QUOTED_IDENTIFIER|ANSI_NULLS)\\b|\\bALTER\\s+DATABASE\\b[^;]{0,80}\\bCOMPATIBILITY_LEVEL\\b"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression kPgRx(
        QStringLiteral("\\b(CREATE|DROP)\\s+EXTENSION\\b|\\bSET\\s+(SESSION\\s+)?sql_compatibility\\b"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression kDamengRx(
        QStringLiteral("\\bSP_SET_PARA_VALUE\\b|\\bALTER\\s+SESSION\\b"),
        QRegularExpression::CaseInsensitiveOption);

    if (isMysqlModeFamily(kind))
        return kMysqlRx.match(sql).hasMatch();
    if (kind == DatabaseKind::SQLServer)
        return kSqlServerRx.match(sql).hasMatch();
    if (kind == DatabaseKind::PostgreSQL || usesGaussCatalog(kind))
        return kPgRx.match(sql).hasMatch();
    if (kind == DatabaseKind::Dameng)
        return kDamengRx.match(sql).hasMatch();
    return false;
}

QVariantMap sessionLanguageStateToVariantMap(const SessionLanguageState &state) {
    QVariantMap m;
    if (!state.mysqlSqlMode.isEmpty())
        m.insert(QStringLiteral("mysqlSqlMode"), state.mysqlSqlMode);
    putOptBool(m, "mysqlAnsiQuotes", state.mysqlAnsiQuotes);
    putOptBool(m, "mysqlNoBackslashEscapes", state.mysqlNoBackslashEscapes);
    putOptBool(m, "mysqlPipesAsConcat", state.mysqlPipesAsConcat);
    putOptBool(m, "mysqlIgnoreSpace", state.mysqlIgnoreSpace);
    putOptBool(m, "mysqlNoUnsignedSubtraction", state.mysqlNoUnsignedSubtraction);
    putOptBool(m, "mariaDbStrictMode", state.mariaDbStrictMode);
    putOptBool(m, "sqlServerQuotedIdentifier", state.sqlServerQuotedIdentifier);
    putOptBool(m, "sqlServerAnsiNulls", state.sqlServerAnsiNulls);
    if (state.sqlServerCompatibilityLevel.has_value())
        m.insert(QStringLiteral("sqlServerCompatibilityLevel"), *state.sqlServerCompatibilityLevel);
    if (state.openGaussMode.has_value()) {
        const auto name = sql::compiler::openGaussModeName(*state.openGaussMode);
        if (!name.empty())
            m.insert(QStringLiteral("openGaussMode"), QString::fromUtf8(name.data(), int(name.size())));
    }
    if (state.damengCompatibleMode.has_value())
        m.insert(QStringLiteral("damengCompatibleMode"), *state.damengCompatibleMode);
    if (!state.installedExtensions.isEmpty())
        m.insert(QStringLiteral("installedExtensions"), state.installedExtensions);
    return m;
}

SessionLanguageState sessionLanguageStateFromVariantMap(const QVariantMap &map) {
    SessionLanguageState state;
    state.mysqlSqlMode = map.value(QStringLiteral("mysqlSqlMode")).toString();
    state.mysqlAnsiQuotes = getOptBool(map, "mysqlAnsiQuotes");
    state.mysqlNoBackslashEscapes = getOptBool(map, "mysqlNoBackslashEscapes");
    state.mysqlPipesAsConcat = getOptBool(map, "mysqlPipesAsConcat");
    state.mysqlIgnoreSpace = getOptBool(map, "mysqlIgnoreSpace");
    state.mysqlNoUnsignedSubtraction = getOptBool(map, "mysqlNoUnsignedSubtraction");
    state.mariaDbStrictMode = getOptBool(map, "mariaDbStrictMode");
    state.sqlServerQuotedIdentifier = getOptBool(map, "sqlServerQuotedIdentifier");
    state.sqlServerAnsiNulls = getOptBool(map, "sqlServerAnsiNulls");
    if (map.contains(QStringLiteral("sqlServerCompatibilityLevel"))) {
        bool ok = false;
        const int lvl = map.value(QStringLiteral("sqlServerCompatibilityLevel")).toInt(&ok);
        if (ok && lvl > 0 && lvl <= 255)
            state.sqlServerCompatibilityLevel = lvl;
    }
    if (map.contains(QStringLiteral("openGaussMode"))) {
        const auto mode = sql::compiler::parseOpenGaussMode(
            map.value(QStringLiteral("openGaussMode")).toString().toStdString());
        if (mode.has_value())
            state.openGaussMode = mode;
    }
    if (map.contains(QStringLiteral("damengCompatibleMode"))) {
        bool ok = false;
        const int dmMode = map.value(QStringLiteral("damengCompatibleMode")).toInt(&ok);
        if (ok && dmMode >= 0 && dmMode <= 16)
            state.damengCompatibleMode = dmMode;
    }
    if (map.contains(QStringLiteral("installedExtensions"))) {
        QStringList exts = map.value(QStringLiteral("installedExtensions")).toStringList();
        exts.sort(Qt::CaseInsensitive);
        exts.removeDuplicates();
        if (int(exts.size()) > kMaxExtensions)
            exts = exts.mid(0, kMaxExtensions);
        state.installedExtensions = exts;
    }
    return state;
}

SessionLanguageState probeSessionLanguageState(Database &db,
                                               DatabaseKind kind,
                                               const Cancellation &cancel) {
    SessionLanguageState state;
    if (cancel && cancel->load())
        return state;
    const QueryLimits lim = probeLimits();
    try {
        if (isMysqlModeFamily(kind)) {
            const auto res = db.execute(QStringLiteral("SELECT @@sql_mode"), lim, cancel);
            if (res.error.isEmpty() && !res.cancelled && !res.rows.isEmpty() && !res.rows.at(0).isEmpty())
                parseMysqlSqlModeInto(res.rows.at(0).at(0).toString(), kind, state);
        } else if (kind == DatabaseKind::SQLServer) {
            const auto res = db.execute(
                QStringLiteral("SELECT @@OPTIONS, (SELECT compatibility_level FROM sys.databases WHERE database_id = DB_ID())"),
                lim, cancel);
            if (res.error.isEmpty() && !res.cancelled && !res.rows.isEmpty()) {
                const auto &row = res.rows.at(0);
                if (!row.isEmpty()) {
                    bool ok = false;
                    const int opts = row.at(0).toInt(&ok);
                    if (ok)
                        parseSqlServerSessionOptionsInto(opts, state);
                }
                if (int(row.size()) >= 2) {
                    bool ok = false;
                    const int lvl = row.at(1).toInt(&ok);
                    if (ok && lvl > 0 && lvl <= 255)
                        state.sqlServerCompatibilityLevel = lvl;
                }
            }
        } else if (kind == DatabaseKind::PostgreSQL) {
            const auto res = db.execute(
                QStringLiteral("SELECT extname FROM pg_catalog.pg_extension ORDER BY extname LIMIT 200"),
                lim, cancel);
            if (res.error.isEmpty() && !res.cancelled && !res.rows.isEmpty()) {
                QStringList exts;
                for (int i = 0; i < int(res.rows.size()) && i < kMaxExtensions; ++i) {
                    const QString name = res.rows.at(i).value(0).toString().trimmed().toLower();
                    if (!name.isEmpty())
                        exts.push_back(name);
                }
                exts.sort();
                exts.removeDuplicates();
                state.installedExtensions = exts;
            }
        } else if (usesGaussCatalog(kind)) {
            const auto res = db.execute(QStringLiteral("SHOW sql_compatibility"), lim, cancel);
            if (res.error.isEmpty() && !res.cancelled && !res.rows.isEmpty() && !res.rows.at(0).isEmpty()) {
                const auto mode = sql::compiler::parseOpenGaussMode(
                    res.rows.at(0).at(0).toString().trimmed().toStdString());
                if (mode.has_value())
                    state.openGaussMode = mode;
            }
        } else if (kind == DatabaseKind::Dameng) {
            const auto res = db.execute(
                QStringLiteral("SELECT PARA_VALUE FROM V$DM_INI WHERE PARA_NAME = 'COMPATIBLE_MODE'"),
                lim, cancel);
            if (res.error.isEmpty() && !res.cancelled && !res.rows.isEmpty() && !res.rows.at(0).isEmpty())
                parseDamengCompatibleModeInto(res.rows.at(0).at(0).toString(), state);
        }
    } catch (const std::exception &) {
        if (cancel && cancel->load())
            throw;
    }
    return state;
}

void applySessionLanguageState(sql::compiler::LanguageOptions &options,
                               const SessionLanguageState &state,
                               DatabaseKind kind) {
    if (isMysqlModeFamily(kind)) {
        if (state.mysqlAnsiQuotes.has_value())
            options.mysqlAnsiQuotes = *state.mysqlAnsiQuotes;
        if (state.mysqlNoBackslashEscapes.has_value())
            options.mysqlNoBackslashEscapes = *state.mysqlNoBackslashEscapes;
        if (state.mysqlPipesAsConcat.has_value())
            options.mysqlPipesAsConcat = *state.mysqlPipesAsConcat;
        if (state.mysqlIgnoreSpace.has_value())
            options.mysqlIgnoreSpace = *state.mysqlIgnoreSpace;
        if (state.mysqlNoUnsignedSubtraction.has_value())
            options.mysqlNoUnsignedSubtraction = state.mysqlNoUnsignedSubtraction;
        if (kind == DatabaseKind::MariaDB && state.mariaDbStrictMode.has_value())
            options.mariaDbStrictMode = state.mariaDbStrictMode;
    } else if (kind == DatabaseKind::SQLServer) {
        if (state.sqlServerQuotedIdentifier.has_value())
            options.sqlServerQuotedIdentifier = *state.sqlServerQuotedIdentifier;
        if (state.sqlServerAnsiNulls.has_value())
            options.sqlServerAnsiNulls = state.sqlServerAnsiNulls;
        if (state.sqlServerCompatibilityLevel.has_value())
            options.sqlServerCompatibilityLevel = state.sqlServerCompatibilityLevel;
    } else if (usesGaussCatalog(kind)) {
        if (state.openGaussMode.has_value())
            options.openGaussMode = state.openGaussMode;
    }
}

void registerPgExtensionTypesIntoSnapshot(MetadataSnapshot &snapshot) {
    if (snapshot.driver != DatabaseKind::PostgreSQL || snapshot.sessionLanguageState.installedExtensions.isEmpty())
        return;
    const QStringList &exts = snapshot.sessionLanguageState.installedExtensions;
    for (int i = 0; i < int(exts.size()); ++i) {
        const QString ext = exts.at(i).toLower();
        if (ext == QLatin1String("vector")) {
            addOpaqueType(snapshot, "vector");
            addOpaqueType(snapshot, "halfvec");
            addOpaqueType(snapshot, "sparsevec");
        } else if (ext == QLatin1String("postgis")) {
            addOpaqueType(snapshot, "geometry");
            addOpaqueType(snapshot, "geography");
            addOpaqueType(snapshot, "box2d");
            addOpaqueType(snapshot, "box3d");
            addOpaqueType(snapshot, "box2df");
        } else if (ext == QLatin1String("citext")) {
            addOpaqueType(snapshot, "citext");
        } else if (ext == QLatin1String("hstore")) {
            addOpaqueType(snapshot, "hstore");
        } else if (ext == QLatin1String("ltree")) {
            addOpaqueType(snapshot, "ltree");
            addOpaqueType(snapshot, "lquery");
            addOpaqueType(snapshot, "ltxtquery");
        } else if (ext == QLatin1String("cube")) {
            addOpaqueType(snapshot, "cube");
        } else if (ext == QLatin1String("isn")) {
            addOpaqueType(snapshot, "ean13");
            addOpaqueType(snapshot, "isbn");
            addOpaqueType(snapshot, "isbn13");
            addOpaqueType(snapshot, "ismn");
            addOpaqueType(snapshot, "issn");
            addOpaqueType(snapshot, "upc");
        }
    }
}

void collectMetadataSessionLanguageState(Database &db,
                                         const ConnectionProfile &profile,
                                         MetadataSnapshot &out,
                                         const Cancellation &cancel) {
    if (cancel && cancel->load())
        return;
    out.sessionLanguageState = probeSessionLanguageState(db, profile.driver, cancel);
    if (out.sessionLanguageState.openGaussMode.has_value() && !out.openGaussMode.has_value())
        out.openGaussMode = out.sessionLanguageState.openGaussMode;
    if (out.sessionLanguageState.sqlServerCompatibilityLevel.has_value() &&
        !out.sqlServerCompatibilityLevel.has_value())
        out.sqlServerCompatibilityLevel = out.sessionLanguageState.sqlServerCompatibilityLevel;
    registerPgExtensionTypesIntoSnapshot(out);
}

void applyMetadataSnapshotLanguageOptions(sql::compiler::LanguageOptions &options,
                                          DatabaseKind kind,
                                          const QString &database,
                                          const std::shared_ptr<const MetadataSnapshot> &snapshot) {
    if (!snapshot || (snapshot->driver != kind && !isGenericJdbc(snapshot->driver)) ||
        snapshot->database != database || !snapshot->usable())
        return;
    applySessionLanguageState(options, snapshot->sessionLanguageState, kind);
}

void maybeProbeQuerySessionLanguageState(Database &db,
                                         DatabaseKind kind,
                                         QueryOutcome &outcome,
                                         const QStringList &executedStatements,
                                         const Cancellation &cancel) {
    if (outcome.sessionClosed || (cancel && cancel->load()))
        return;
    bool shouldProbe = outcome.sessionContextChanged || outcome.catalogChanged;
    if (!shouldProbe) {
        for (int i = 0; i < int(executedStatements.size()); ++i) {
            if (statementMayChangeSessionLanguageState(kind, executedStatements.at(i))) {
                shouldProbe = true;
                break;
            }
        }
    }
    if (!shouldProbe)
        return;
    const SessionLanguageState state = probeSessionLanguageState(db, kind, cancel);
    if (state.hasAny())
        outcome.sessionLanguagePatch = sessionLanguageStateToVariantMap(state);
}

} // namespace quesail
