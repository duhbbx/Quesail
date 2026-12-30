// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/catalog_filter.hpp"
#include "quesail/i18n.hpp"

#include <QJsonArray>
#include <QJsonDocument>
#include <QSet>

namespace quesail {
namespace {

constexpr int kMaxPatternLength = 256;

QStringList normalizePatternList(const QStringList &raw) {
    QStringList out;
    QSet<QString> seen;
    for (const QString &entry : raw) {
        const QString trimmed = entry.trimmed();
        if (trimmed.isEmpty() || seen.contains(trimmed))
            continue;
        if (trimmed.size() > kMaxPatternLength)
            continue;
        seen.insert(trimmed);
        out.append(trimmed);
        if (int(out.size()) >= kMaxCatalogFilterPatterns)
            break;
    }
    return out;
}

QString encodeScopePart(const QString &s) {
    return QString::fromLatin1(s.toUtf8().toBase64(QByteArray::Base64UrlEncoding |
                                                   QByteArray::OmitTrailingEquals));
}

QString buildScopeKey(const QString &profileId,
                      const QString &database,
                      const QString &schema,
                      const QString &folderKind) {
    return QStringLiteral("%1|%2|%3|%4")
        .arg(encodeScopePart(profileId),
             encodeScopePart(database),
             encodeScopePart(schema),
             encodeScopePart(folderKind));
}

bool isMysqlPushdownFamily(DatabaseKind kind) {
    switch (kind) {
    case DatabaseKind::MySQL:
    case DatabaseKind::MariaDB:
    case DatabaseKind::TiDB:
    case DatabaseKind::OceanBase:
    case DatabaseKind::PolarDbMySql:
    case DatabaseKind::PolarDbX:
    case DatabaseKind::PolarDbXStandard:
    case DatabaseKind::GoldenDb:
    case DatabaseKind::GreatSql:
    case DatabaseKind::Doris:
    case DatabaseKind::StarRocks:
        return true;
    default:
        return false;
    }
}

bool isPostgresPushdownFamily(DatabaseKind kind) {
    switch (kind) {
    case DatabaseKind::PostgreSQL:
    case DatabaseKind::CustomPostgres:
    case DatabaseKind::PolarDbPostgres:
    case DatabaseKind::OpenGauss:
    case DatabaseKind::GaussDb:
    case DatabaseKind::Kingbase:
    case DatabaseKind::HighGo:
    case DatabaseKind::IvorySql:
    case DatabaseKind::TimescaleDb:
    case DatabaseKind::CockroachDb:
    case DatabaseKind::YugabyteDb:
    case DatabaseKind::OpenTenBase:
    case DatabaseKind::DuckDb:
    case DatabaseKind::Doltgres:
        return true;
    default:
        return false;
    }
}

bool patternSafeForSqlPushdown(const QString &pattern) {
    if (pattern.isEmpty() || pattern.size() > kMaxPatternLength)
        return false;
    for (int i = 0; i < int(pattern.size()); ++i) {
        const ushort ch = pattern.at(i).unicode();
        if (ch == 0 || ch == '\r' || ch == '\n')
            return false;
    }
    return true;
}

QString wildcardToSqlLike(const QString &pattern,
                          DatabaseKind driver,
                          bool caseSensitive,
                          bool &useBackslashEscape) {
    useBackslashEscape = (driver == DatabaseKind::ClickHouse);
    const bool isSqlServer = (driver == DatabaseKind::SQLServer);
    const QChar esc = useBackslashEscape ? QLatin1Char('\\') : QLatin1Char('!');
    QString out;
    out.reserve(int(pattern.size()) + 8);
    for (int i = 0; i < int(pattern.size()); ++i) {
        const QChar ch = pattern.at(i);
        if (ch == QLatin1Char('\\') && i + 1 < int(pattern.size())) {
            const QChar next = pattern.at(i + 1);
            if (next == QLatin1Char('*') || next == QLatin1Char('%') ||
                next == QLatin1Char('?') || next == QLatin1Char('_') ||
                next == QLatin1Char('\\')) {
                if (next == QLatin1Char('%') || next == QLatin1Char('_') ||
                    next == esc || (isSqlServer && next == QLatin1Char('['))) {
                    out.append(esc);
                }
                out.append(next);
                ++i;
                continue;
            }
        }
        if (ch == QLatin1Char('*') || ch == QLatin1Char('%')) {
            out.append(QLatin1Char('%'));
        } else if (ch == QLatin1Char('?') || ch == QLatin1Char('_')) {
            out.append(QLatin1Char('_'));
        } else if (ch == QLatin1Char('\'')) {
            out.append(QStringLiteral("''"));
        } else if (ch == esc || (isSqlServer && ch == QLatin1Char('['))) {
            out.append(esc);
            out.append(ch);
        } else {
            out.append(caseSensitive ? ch : ch.toLower());
        }
    }
    return out;
}

QString formatLikePredicate(DatabaseKind driver,
                            const QString &columnExpr,
                            const QString &pattern,
                            bool caseSensitive) {
    bool useBackslash = false;
    const QString likeLit = QLatin1Char('\'') +
                            wildcardToSqlLike(pattern, driver, caseSensitive, useBackslash) +
                            QLatin1Char('\'');
    if (driver == DatabaseKind::ClickHouse) {
        return QStringLiteral("%1 %2 %3")
            .arg(columnExpr,
                 caseSensitive ? QStringLiteral("LIKE") : QStringLiteral("ILIKE"),
                 likeLit);
    }
    if (isPostgresPushdownFamily(driver)) {
        return QStringLiteral("%1 %2 %3 ESCAPE '!'")
            .arg(columnExpr,
                 caseSensitive ? QStringLiteral("LIKE") : QStringLiteral("ILIKE"),
                 likeLit);
    }
    if (isMysqlPushdownFamily(driver)) {
        if (caseSensitive) {
            return QStringLiteral("BINARY %1 LIKE %2 ESCAPE '!'").arg(columnExpr, likeLit);
        }
        return QStringLiteral("LOWER(%1) LIKE %2 ESCAPE '!'").arg(columnExpr, likeLit);
    }
    if (caseSensitive) {
        return QStringLiteral("%1 LIKE %2 ESCAPE '!'").arg(columnExpr, likeLit);
    }
    return QStringLiteral("LOWER(%1) LIKE %2 ESCAPE '!'").arg(columnExpr, likeLit);
}

QString targetFolderKindForResult(const CatalogNode &parent) {
    if (isFilterableCatalogFolderKind(parent.kind))
        return parent.kind;
    if (parent.kind == QLatin1String("connection"))
        return QStringLiteral("databases");
    if (parent.kind == QLatin1String("database"))
        return QStringLiteral("schemas");
    return {};
}

bool childMatchesTargetFolder(const QString &folderKind, const QString &childKind) {
    if (folderKind == QLatin1String("tables"))
        return childKind == QLatin1String("table") || childKind == QLatin1String("foreignTable") ||
               childKind == QLatin1String("dynamicTable");
    if (folderKind == QLatin1String("views"))
        return childKind == QLatin1String("view");
    if (folderKind == QLatin1String("materializedViews"))
        return childKind == QLatin1String("materializedView") ||
               childKind == QLatin1String("indexedView") ||
               childKind == QLatin1String("mqt");
    if (folderKind == QLatin1String("functions"))
        return childKind == QLatin1String("function") || childKind == QLatin1String("builtin");
    if (folderKind == QLatin1String("procedures"))
        return childKind == QLatin1String("procedure");
    if (folderKind == QLatin1String("triggers"))
        return childKind == QLatin1String("trigger") || childKind == QLatin1String("ddlTrigger");
    if (folderKind == QLatin1String("sequences"))
        return childKind == QLatin1String("sequence");
    if (folderKind == QLatin1String("events"))
        return childKind == QLatin1String("event");
    if (folderKind == QLatin1String("packages"))
        return childKind == QLatin1String("package");
    if (folderKind == QLatin1String("databases"))
        return childKind == QLatin1String("database") || childKind == QLatin1String("schema");
    if (folderKind == QLatin1String("schemas"))
        return childKind == QLatin1String("schema");
    if (folderKind == QLatin1String("collections"))
        return childKind == QLatin1String("collection");
    return false;
}

} // namespace

QJsonObject CatalogObjectFilter::toJson() const {
    QJsonObject obj;
    obj.insert(QStringLiteral("enabled"), enabled);
    obj.insert(QStringLiteral("caseSensitive"), caseSensitive);
    obj.insert(QStringLiteral("useRegex"), useRegex);
    QJsonArray inc;
    for (const QString &p : normalizePatternList(includePatterns))
        inc.append(p);
    QJsonArray exc;
    for (const QString &p : normalizePatternList(excludePatterns))
        exc.append(p);
    obj.insert(QStringLiteral("include"), inc);
    obj.insert(QStringLiteral("exclude"), exc);
    return obj;
}

CatalogObjectFilter CatalogObjectFilter::fromJson(const QJsonObject &obj) {
    CatalogObjectFilter f;
    f.enabled = obj.value(QStringLiteral("enabled")).toBool(true);
    f.caseSensitive = obj.value(QStringLiteral("caseSensitive")).toBool(false);
    f.useRegex = obj.value(QStringLiteral("useRegex")).toBool(false);
    QStringList inc;
    for (const QJsonValue &v : obj.value(QStringLiteral("include")).toArray()) {
        if (v.isString())
            inc.append(v.toString());
    }
    QStringList exc;
    for (const QJsonValue &v : obj.value(QStringLiteral("exclude")).toArray()) {
        if (v.isString())
            exc.append(v.toString());
    }
    f.includePatterns = normalizePatternList(inc);
    f.excludePatterns = normalizePatternList(exc);
    return f;
}

QString CatalogObjectFilter::summaryText() const {
    if (isEmpty())
        return quesail::trText(QStringLiteral("未设置规则"));
    QStringList parts;
    if (!includePatterns.isEmpty())
        parts.append(quesail::trText(QStringLiteral("包含 %1 条")).arg(includePatterns.size()));
    if (!excludePatterns.isEmpty())
        parts.append(quesail::trText(QStringLiteral("排除 %1 条")).arg(excludePatterns.size()));
    if (!enabled)
        parts.append(quesail::trText(QStringLiteral("已停用")));
    return parts.join(QStringLiteral(" · "));
}

QString CatalogObjectFilter::tooltipDetails() const {
    if (isEmpty())
        return {};
    QStringList lines;
    lines.append(quesail::trText(QStringLiteral("对象过滤器（%1）")).arg(
        enabled ? quesail::trText(QStringLiteral("已启用"))
                : quesail::trText(QStringLiteral("已停用"))));
    if (!includePatterns.isEmpty()) {
        lines.append(quesail::trText(QStringLiteral("包含：%1")).arg(includePatterns.join(QStringLiteral(", "))));
    }
    if (!excludePatterns.isEmpty()) {
        lines.append(quesail::trText(QStringLiteral("排除：%1")).arg(excludePatterns.join(QStringLiteral(", "))));
    }
    if (useRegex)
        lines.append(quesail::trText(QStringLiteral("匹配模式：正则表达式")));
    if (caseSensitive)
        lines.append(quesail::trText(QStringLiteral("区分大小写：是")));
    return lines.join(QLatin1Char('\n'));
}

QString CatalogFilterScope::storageKey() const {
    return buildScopeKey(profileId, database, schema, folderKind);
}

QString CatalogFilterScope::connectionKey() const {
    return buildScopeKey(profileId, {}, {}, folderKind);
}

QVector<CatalogFilterPreset> builtinCatalogFilterPresets() {
    QVector<CatalogFilterPreset> presets;
    {
        CatalogObjectFilter f;
        f.excludePatterns = QStringList{
            QStringLiteral("tmp_*"), QStringLiteral("temp_*"),
            QStringLiteral("*_tmp"), QStringLiteral("*_bak"),
            QStringLiteral("*_backup"), QStringLiteral("*_old")
        };
        presets.push_back(CatalogFilterPreset{
            QStringLiteral("exclude_tmp_bak"),
            quesail::trText(QStringLiteral("排除临时与备份表")),
            quesail::trText(QStringLiteral("隐藏 tmp_*、*_bak、*_backup、*_old")),
            std::move(f)
        });
    }
    {
        CatalogObjectFilter f;
        f.excludePatterns = QStringList{
            QStringLiteral("qrtz_*"), QStringLiteral("QRTZ_*"),
            QStringLiteral("act_*"), QStringLiteral("ACT_*"),
            QStringLiteral("flw_*"), QStringLiteral("FLW_*"),
            QStringLiteral("undo_log")
        };
        presets.push_back(CatalogFilterPreset{
            QStringLiteral("exclude_scheduler_bpm"),
            quesail::trText(QStringLiteral("排除定时任务与流程表")),
            quesail::trText(QStringLiteral("隐藏 Quartz / Activiti / Flowable / undo_log")),
            std::move(f)
        });
    }
    {
        CatalogObjectFilter f;
        f.excludePatterns = QStringList{
            QStringLiteral("sys_*"), QStringLiteral("audit_*"),
            QStringLiteral("*_log"), QStringLiteral("*_logs"),
            QStringLiteral("*_his"), QStringLiteral("*_history")
        };
        presets.push_back(CatalogFilterPreset{
            QStringLiteral("exclude_system_audit"),
            quesail::trText(QStringLiteral("排除系统与审计日志表")),
            quesail::trText(QStringLiteral("隐藏 sys_*、audit_*、*_log、*_history")),
            std::move(f)
        });
    }
    {
        CatalogObjectFilter f;
        f.useRegex = true;
        f.excludePatterns = QStringList{
            QStringLiteral(".*_20\\d{2}(0[1-9]|1[0-2])(\\d{2})?$")
        };
        presets.push_back(CatalogFilterPreset{
            QStringLiteral("exclude_date_shards"),
            quesail::trText(QStringLiteral("隐藏按日期分表")),
            quesail::trText(QStringLiteral("使用正则隐藏 *_20YYMM / *_20YYMMDD 分表")),
            std::move(f)
        });
    }
    return presets;
}

QStringList parseFilterPatternLines(const QString &rawText) {
    QString normalized = rawText;
    normalized.replace(QLatin1Char('\r'), QLatin1Char('\n'));
    normalized.replace(QLatin1Char(','), QLatin1Char('\n'));
    normalized.replace(QLatin1Char(';'), QLatin1Char('\n'));
    return normalizePatternList(normalized.split(QLatin1Char('\n'), Qt::SkipEmptyParts));
}

QRegularExpression compileCatalogFilterPattern(const QString &pattern,
                                               bool useRegex,
                                               bool caseSensitive,
                                               QString *errorOut) {
    if (errorOut)
        errorOut->clear();
    const QRegularExpression::PatternOptions opts =
        caseSensitive ? QRegularExpression::NoPatternOption
                      : QRegularExpression::CaseInsensitiveOption;
    if (useRegex) {
        QRegularExpression rx(pattern, opts);
        if (!rx.isValid() && errorOut)
            *errorOut = rx.errorString();
        return rx;
    }
    QString regexStr;
    regexStr.reserve(int(pattern.size()) * 2 + 8);
    regexStr.append(QStringLiteral("^(?:"));
    for (int i = 0; i < int(pattern.size()); ++i) {
        const QChar ch = pattern.at(i);
        if (ch == QLatin1Char('\\') && i + 1 < int(pattern.size())) {
            const QChar next = pattern.at(i + 1);
            if (next == QLatin1Char('*') || next == QLatin1Char('%') ||
                next == QLatin1Char('?') || next == QLatin1Char('_') ||
                next == QLatin1Char('\\')) {
                regexStr.append(QRegularExpression::escape(next));
                ++i;
                continue;
            }
        }
        if (ch == QLatin1Char('*') || ch == QLatin1Char('%')) {
            regexStr.append(QStringLiteral(".*"));
        } else if (ch == QLatin1Char('?') || ch == QLatin1Char('_')) {
            regexStr.append(QLatin1Char('.'));
        } else {
            regexStr.append(QRegularExpression::escape(ch));
        }
    }
    regexStr.append(QStringLiteral(")$"));
    QRegularExpression rx(regexStr, opts);
    if (!rx.isValid() && errorOut)
        *errorOut = rx.errorString();
    return rx;
}

bool validateCatalogObjectFilter(const CatalogObjectFilter &filter, QString *errorOut) {
    if (errorOut)
        errorOut->clear();
    QString err;
    for (const QString &p : filter.includePatterns) {
        const QRegularExpression rx = compileCatalogFilterPattern(p, filter.useRegex, filter.caseSensitive, &err);
        if (!rx.isValid()) {
            if (errorOut)
                *errorOut = quesail::trText(QStringLiteral("包含规则无效（%1）：%2")).arg(p, err);
            return false;
        }
    }
    for (const QString &p : filter.excludePatterns) {
        const QRegularExpression rx = compileCatalogFilterPattern(p, filter.useRegex, filter.caseSensitive, &err);
        if (!rx.isValid()) {
            if (errorOut)
                *errorOut = quesail::trText(QStringLiteral("排除规则无效（%1）：%2")).arg(p, err);
            return false;
        }
    }
    return true;
}

bool matchesCatalogObjectFilter(const QString &objectName, const CatalogObjectFilter &filter) {
    if (!filter.isActive())
        return true;
    if (!filter.includePatterns.isEmpty()) {
        bool matchedInclude = false;
        for (const QString &p : filter.includePatterns) {
            const QRegularExpression rx =
                compileCatalogFilterPattern(p, filter.useRegex, filter.caseSensitive);
            if (rx.isValid() && rx.match(objectName).hasMatch()) {
                matchedInclude = true;
                break;
            }
        }
        if (!matchedInclude)
            return false;
    }
    for (const QString &p : filter.excludePatterns) {
        const QRegularExpression rx =
            compileCatalogFilterPattern(p, filter.useRegex, filter.caseSensitive);
        if (rx.isValid() && rx.match(objectName).hasMatch())
            return false;
    }
    return true;
}

QString suggestPrefixPatternForObject(const QString &objectName) {
    const QString name = objectName.trimmed();
    if (name.isEmpty())
        return {};
    const int underscore = name.indexOf(QLatin1Char('_'));
    if (underscore > 0 && underscore < int(name.size()) - 1)
        return name.left(underscore + 1) + QLatin1Char('*');
    const int dash = name.indexOf(QLatin1Char('-'));
    if (dash > 0 && dash < int(name.size()) - 1)
        return name.left(dash + 1) + QLatin1Char('*');
    const int take = qMin(4, int(name.size()));
    return name.left(take) + QLatin1Char('*');
}

bool isFilterableCatalogFolderKind(const QString &kind) {
    static const QStringList kFolders = QStringList{
        QStringLiteral("tables"), QStringLiteral("views"),
        QStringLiteral("materializedViews"), QStringLiteral("functions"),
        QStringLiteral("procedures"), QStringLiteral("triggers"),
        QStringLiteral("sequences"), QStringLiteral("events"),
        QStringLiteral("packages"), QStringLiteral("databases"),
        QStringLiteral("schemas"), QStringLiteral("collections")
    };
    return kFolders.contains(kind);
}

bool isFilterableCatalogObjectKind(const QString &kind) {
    return !parentFolderKindForObjectKind(kind).isEmpty();
}

QString effectiveFilterFolderKind(const CatalogNode &node, DatabaseKind driver) {
    if (isFilterableCatalogFolderKind(node.kind))
        return node.kind;
    if (node.kind == QLatin1String("connection"))
        return usesSchemaAtConnection(driver) ? QStringLiteral("schemas") : QStringLiteral("databases");
    if (node.kind == QLatin1String("database")) {
        if (driver == DatabaseKind::SQLite || isMySqlFamily(driver))
            return QStringLiteral("tables");
        return QStringLiteral("schemas");
    }
    return {};
}

QString parentFolderKindForObjectKind(const QString &objectKind) {
    if (objectKind == QLatin1String("table") || objectKind == QLatin1String("foreignTable") ||
        objectKind == QLatin1String("dynamicTable"))
        return QStringLiteral("tables");
    if (objectKind == QLatin1String("view"))
        return QStringLiteral("views");
    if (objectKind == QLatin1String("materializedView") ||
        objectKind == QLatin1String("indexedView") ||
        objectKind == QLatin1String("mqt"))
        return QStringLiteral("materializedViews");
    if (objectKind == QLatin1String("function") || objectKind == QLatin1String("builtin"))
        return QStringLiteral("functions");
    if (objectKind == QLatin1String("procedure"))
        return QStringLiteral("procedures");
    if (objectKind == QLatin1String("trigger") || objectKind == QLatin1String("ddlTrigger"))
        return QStringLiteral("triggers");
    if (objectKind == QLatin1String("sequence"))
        return QStringLiteral("sequences");
    if (objectKind == QLatin1String("event"))
        return QStringLiteral("events");
    if (objectKind == QLatin1String("package"))
        return QStringLiteral("packages");
    if (objectKind == QLatin1String("database"))
        return QStringLiteral("databases");
    if (objectKind == QLatin1String("schema"))
        return QStringLiteral("schemas");
    if (objectKind == QLatin1String("collection"))
        return QStringLiteral("collections");
    return {};
}

QString catalogFilterFolderDisplayName(const QString &folderKind) {
    if (folderKind == QLatin1String("tables")) return quesail::trText(QStringLiteral("表"));
    if (folderKind == QLatin1String("views")) return quesail::trText(QStringLiteral("视图"));
    if (folderKind == QLatin1String("materializedViews")) return quesail::trText(QStringLiteral("物化视图"));
    if (folderKind == QLatin1String("functions")) return quesail::trText(QStringLiteral("函数"));
    if (folderKind == QLatin1String("procedures")) return quesail::trText(QStringLiteral("存储过程"));
    if (folderKind == QLatin1String("triggers")) return quesail::trText(QStringLiteral("触发器"));
    if (folderKind == QLatin1String("sequences")) return quesail::trText(QStringLiteral("序列"));
    if (folderKind == QLatin1String("events")) return quesail::trText(QStringLiteral("事件"));
    if (folderKind == QLatin1String("packages")) return quesail::trText(QStringLiteral("包"));
    if (folderKind == QLatin1String("databases")) return quesail::trText(QStringLiteral("数据库"));
    if (folderKind == QLatin1String("schemas")) return quesail::trText(QStringLiteral("模式"));
    if (folderKind == QLatin1String("collections")) return quesail::trText(QStringLiteral("集合"));
    return folderKind;
}

CatalogObjectFilter loadExactCatalogObjectFilter(const QJsonObject &tableSettings,
                                                 const CatalogFilterScope &scope) {
    const QJsonObject map = tableSettings.value(QString::fromLatin1(kCatalogObjectFiltersSettingsKey)).toObject();
    const QJsonValue val = map.value(scope.storageKey());
    if (!val.isObject())
        return {};
    return CatalogObjectFilter::fromJson(val.toObject());
}

CatalogObjectFilter resolveCatalogObjectFilter(const QJsonObject &tableSettings,
                                               const QString &profileId,
                                               const CatalogNode &parentNode,
                                               DatabaseKind driver,
                                               bool *inheritedFromConnection) {
    if (inheritedFromConnection)
        *inheritedFromConnection = false;
    const QString folderKind = effectiveFilterFolderKind(parentNode, driver);
    if (profileId.isEmpty() || folderKind.isEmpty())
        return {};

    CatalogFilterScope exact;
    exact.profileId = profileId;
    exact.database = parentNode.database;
    exact.schema = parentNode.schema;
    exact.folderKind = folderKind;
    const CatalogObjectFilter exactFilter = loadExactCatalogObjectFilter(tableSettings, exact);
    if (!exactFilter.isEmpty())
        return exactFilter;

    if (!exact.isConnectionLevel()) {
        CatalogFilterScope conn;
        conn.profileId = profileId;
        conn.folderKind = folderKind;
        const CatalogObjectFilter connFilter = loadExactCatalogObjectFilter(tableSettings, conn);
        if (!connFilter.isEmpty()) {
            if (inheritedFromConnection)
                *inheritedFromConnection = true;
            return connFilter;
        }
    }
    return {};
}

void saveCatalogObjectFilter(QJsonObject &tableSettings,
                             const CatalogFilterScope &scope,
                             const CatalogObjectFilter &filter) {
    const QString rootKey = QString::fromLatin1(kCatalogObjectFiltersSettingsKey);
    QJsonObject map = tableSettings.value(rootKey).toObject();
    if (filter.isEmpty()) {
        map.remove(scope.storageKey());
    } else {
        map.insert(scope.storageKey(), filter.toJson());
    }
    if (map.isEmpty())
        tableSettings.remove(rootKey);
    else
        tableSettings.insert(rootKey, map);
}

void clearCatalogObjectFilter(QJsonObject &tableSettings,
                              const CatalogFilterScope &scope) {
    saveCatalogObjectFilter(tableSettings, scope, {});
}

void clearAllConnectionCatalogFilters(QJsonObject &tableSettings,
                                      const QString &profileId) {
    const QString rootKey = QString::fromLatin1(kCatalogObjectFiltersSettingsKey);
    QJsonObject map = tableSettings.value(rootKey).toObject();
    const QString prefix = encodeScopePart(profileId) + QLatin1Char('|');
    QStringList toRemove;
    for (auto it = map.constBegin(); it != map.constEnd(); ++it) {
        if (it.key().startsWith(prefix))
            toRemove.append(it.key());
    }
    for (const QString &k : toRemove)
        map.remove(k);
    if (map.isEmpty())
        tableSettings.remove(rootKey);
    else
        tableSettings.insert(rootKey, map);
}

bool hasAnyConnectionCatalogFilters(const QJsonObject &tableSettings,
                                    const QString &profileId) {
    const QString rootKey = QString::fromLatin1(kCatalogObjectFiltersSettingsKey);
    const QJsonObject map = tableSettings.value(rootKey).toObject();
    const QString prefix = encodeScopePart(profileId) + QLatin1Char('|');
    for (auto it = map.constBegin(); it != map.constEnd(); ++it) {
        if (it.key().startsWith(prefix))
            return true;
    }
    return false;
}

void attachCatalogFilterToNode(CatalogNode &node,
                               const CatalogObjectFilter &filter) {
    const QString key = QString::fromLatin1(kCatalogFilterNodePropertyKey);
    if (!filter.isActive()) {
        node.tableProperties.remove(key);
        return;
    }
    node.tableProperties.insert(
        key, QString::fromUtf8(QJsonDocument(filter.toJson()).toJson(QJsonDocument::Compact)));
}

CatalogObjectFilter extractCatalogFilterFromNode(const CatalogNode &node) {
    const QString key = QString::fromLatin1(kCatalogFilterNodePropertyKey);
    const QString raw = node.tableProperties.value(key).toString();
    if (raw.isEmpty())
        return {};
    const QJsonDocument doc = QJsonDocument::fromJson(raw.toUtf8());
    if (!doc.isObject())
        return {};
    return CatalogObjectFilter::fromJson(doc.object());
}

QString buildCatalogSqlPushdownClause(DatabaseKind driver,
                                      const QString &columnExpr,
                                      const CatalogObjectFilter &filter) {
    if (!filter.isActive() || filter.useRegex || columnExpr.trimmed().isEmpty())
        return {};
    const QStringList inc = normalizePatternList(filter.includePatterns);
    const QStringList exc = normalizePatternList(filter.excludePatterns);
    if (int(inc.size()) > kMaxSqlPushdownPatterns || int(exc.size()) > kMaxSqlPushdownPatterns)
        return {};
    for (const QString &p : inc) {
        if (!patternSafeForSqlPushdown(p))
            return {};
    }
    for (const QString &p : exc) {
        if (!patternSafeForSqlPushdown(p))
            return {};
    }

    QStringList clauses;
    if (!inc.isEmpty()) {
        QStringList incParts;
        for (const QString &p : inc)
            incParts.append(formatLikePredicate(driver, columnExpr, p, filter.caseSensitive));
        clauses.append(QLatin1Char('(') + incParts.join(QStringLiteral(" OR ")) + QLatin1Char(')'));
    }
    if (!exc.isEmpty()) {
        QStringList excParts;
        for (const QString &p : exc)
            excParts.append(formatLikePredicate(driver, columnExpr, p, filter.caseSensitive));
        clauses.append(QStringLiteral("NOT (") + excParts.join(QStringLiteral(" OR ")) + QLatin1Char(')'));
    }
    if (clauses.isEmpty())
        return {};
    return QStringLiteral(" AND (") + clauses.join(QStringLiteral(" AND ")) + QLatin1Char(')');
}

QString catalogFilterSqlClause(DatabaseKind driver,
                               const QString &columnExpr,
                               const CatalogNode &parentNode) {
    const CatalogObjectFilter filter = extractCatalogFilterFromNode(parentNode);
    return buildCatalogSqlPushdownClause(driver, columnExpr, filter);
}

void applyCatalogObjectFilterToResult(const CatalogNode &parent,
                                      CatalogResult &result) {
    if (!result.error.isEmpty() || result.cancelled)
        return;
    const CatalogObjectFilter filter = extractCatalogFilterFromNode(parent);
    if (!filter.isActive())
        return;
    const QString targetFolder = targetFolderKindForResult(parent);
    if (targetFolder.isEmpty())
        return;
    result.filterApplied = true;
    int filteredOut = 0;
    QVector<CatalogNode> kept;
    kept.reserve(int(result.nodes.size()));
    for (int i = 0; i < int(result.nodes.size()); ++i) {
        const CatalogNode &child = result.nodes.at(i);
        if (child.kind == QLatin1String("note") || !childMatchesTargetFolder(targetFolder, child.kind)) {
            kept.push_back(child);
            continue;
        }
        if (matchesCatalogObjectFilter(child.name, filter)) {
            kept.push_back(child);
        } else {
            ++filteredOut;
        }
    }
    result.nodes = std::move(kept);
    result.filteredOutCount = filteredOut;
}

} // namespace quesail
