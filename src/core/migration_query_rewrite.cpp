// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "migration_query_rewrite.hpp"

#include "migration_dialect_caps.hpp"
#include "migration_engine_internal.hpp"
#include "quesail/i18n.hpp"

#include <QRegularExpression>

namespace quesail {
namespace migration_qrw {
namespace {

void addUniqueNote(QStringList &notes, const QString &note) {
    const QString t = note.trimmed();
    if (!t.isEmpty() && !notes.contains(t))
        notes.append(t);
}

void escalateStatus(DdlConversionStatus &status, DdlConversionStatus next) {
    if (static_cast<int>(next) > static_cast<int>(status))
        status = next;
}

int maxConstraintIdentLength(DatabaseKind targetKind) {
    if (usesPostgresCompatibleSql(targetKind) || usesPostgresCatalogDdl(targetKind) ||
        usesGaussCatalog(targetKind) || targetKind == DatabaseKind::Kingbase ||
        targetKind == DatabaseKind::UxDb) {
        return 63;
    }
    return isMySqlFamily(targetKind) ? 64 : 128;
}

QString splitTopLevelItems(const QString &selectList, QStringList &outItems) {
    outItems.clear();
    int pDepth = 0;
    bool inStr = false;
    int start = 0;
    for (int i = 0; i < selectList.size(); ++i) {
        const QChar c = selectList[i];
        if (inStr) {
            if (c == QLatin1Char('\'')) {
                if (i + 1 < selectList.size() && selectList[i + 1] == QLatin1Char('\''))
                    ++i;
                else
                    inStr = false;
            }
            continue;
        }
        if (c == QLatin1Char('\'')) {
            inStr = true;
        } else if (c == QLatin1Char('(')) {
            ++pDepth;
        } else if (c == QLatin1Char(')')) {
            pDepth = qMax(0, pDepth - 1);
        } else if (c == QLatin1Char(',') && pDepth == 0) {
            const QString item = selectList.mid(start, i - start).trimmed();
            if (!item.isEmpty())
                outItems.append(item);
            start = i + 1;
        }
    }
    const QString tail = selectList.mid(start).trimmed();
    if (!tail.isEmpty())
        outItems.append(tail);
    return {};
}

QString findMatchingCloseParen(const QString &s, int openPos, int &closeOut) {
    closeOut = -1;
    if (openPos < 0 || openPos >= s.size() || s[openPos] != QLatin1Char('('))
        return {};
    int depth = 0;
    bool inStr = false;
    for (int i = openPos; i < s.size(); ++i) {
        const QChar c = s[i];
        if (inStr) {
            if (c == QLatin1Char('\'')) {
                if (i + 1 < s.size() && s[i + 1] == QLatin1Char('\''))
                    ++i;
                else
                    inStr = false;
            }
            continue;
        }
        if (c == QLatin1Char('\''))
            inStr = true;
        else if (c == QLatin1Char('('))
            ++depth;
        else if (c == QLatin1Char(')')) {
            if (--depth == 0) {
                closeOut = i;
                return s.mid(openPos + 1, i - openPos - 1);
            }
        }
    }
    return {};
}

QString rewriteConnectBySelectBody(const QString &selectBody,
                                   const QString &cteName,
                                   DatabaseKind targetKind,
                                   bool &rewrote) {
    rewrote = false;
    static const QRegularExpression cbRx(
        QStringLiteral("(?is)^\\s*SELECT\\s+(.+?)\\s+FROM\\s+([^\\s]+)(?:\\s+(?:AS\\s+)?([A-Za-z_][A-Za-z0-9_]*))?\\s+START\\s+WITH\\s+(.+?)\\s+CONNECT\\s+BY\\s+(?:NOCYCLE\\s+)?PRIOR\\s+([A-Za-z_][A-Za-z0-9_.]*)\\s*=\\s*([A-Za-z_][A-Za-z0-9_.]*)\\s*$"));
    const auto m = cbRx.match(selectBody.trimmed());
    if (!m.hasMatch())
        return selectBody;

    const QString selectListRaw = m.captured(1).trimmed();
    const QString baseTable = m.captured(2).trimmed();
    const QString rootCond = m.captured(4).trimmed();
    QString priorCol = m.captured(5).trimmed();
    QString otherCol = m.captured(6).trimmed();

    // Strip any table alias prefix on join columns
    const int pDot = priorCol.lastIndexOf(QLatin1Char('.'));
    if (pDot >= 0) priorCol = priorCol.mid(pDot + 1);
    const int oDot = otherCol.lastIndexOf(QLatin1Char('.'));
    if (oDot >= 0) otherCol = otherCol.mid(oDot + 1);

    const bool mySqlLike = isMySqlFamily(targetKind);
    const bool pgOrSqlite = migration_caps::capabilitiesFor(targetKind).usesPlPgSqlProceduralFamily ||
                            migration_detail::isSqliteFamily(targetKind);

    QStringList items;
    splitTopLevelItems(selectListRaw, items);
    if (items.isEmpty())
        return selectBody;

    static const QRegularExpression levelRx(
        QStringLiteral("(?i)^LEVEL(?:\\s+(?:AS\\s+)?([A-Za-z_][A-Za-z0-9_]*))?$"));
    static const QRegularExpression pathRx(
        QStringLiteral("(?i)^SYS_CONNECT_BY_PATH\\s*\\(\\s*([^,()]+?)\\s*,\\s*('(?:''|[^'])*')\\s*\\)(?:\\s+(?:AS\\s+)?([A-Za-z_][A-Za-z0-9_]*))?$"));

    QStringList anchorItems;
    QStringList recursiveItems;
    for (const QString &item : items) {
        const auto lm = levelRx.match(item);
        if (lm.hasMatch()) {
            const QString alias = lm.captured(1).isEmpty() ? QStringLiteral("lvl") : lm.captured(1);
            anchorItems.append(QStringLiteral("1 AS %1").arg(alias));
            recursiveItems.append(QStringLiteral("_p.%1 + 1 AS %1").arg(alias));
            continue;
        }
        const auto pm = pathRx.match(item);
        if (pm.hasMatch()) {
            QString colExpr = pm.captured(1).trimmed();
            const int cDot = colExpr.lastIndexOf(QLatin1Char('.'));
            if (cDot >= 0) colExpr = colExpr.mid(cDot + 1);
            const QString sep = pm.captured(2);
            const QString alias = pm.captured(3).isEmpty() ? QStringLiteral("path") : pm.captured(3);
            if (mySqlLike) {
                anchorItems.append(QStringLiteral("CAST(CONCAT(%1, %2) AS CHAR(4000)) AS %3").arg(sep, colExpr, alias));
                recursiveItems.append(QStringLiteral("CONCAT(_p.%1, %2, _c.%3) AS %1").arg(alias, sep, colExpr));
            } else if (pgOrSqlite) {
                anchorItems.append(QStringLiteral("CAST(%1 || CAST(%2 AS TEXT) AS TEXT) AS %3").arg(sep, colExpr, alias));
                recursiveItems.append(QStringLiteral("(_p.%1 || %2 || CAST(_c.%3 AS TEXT)) AS %1").arg(alias, sep, colExpr));
            } else {
                anchorItems.append(QStringLiteral("CAST(%1 + CAST(%2 AS NVARCHAR(MAX)) AS NVARCHAR(MAX)) AS %3").arg(sep, colExpr, alias));
                recursiveItems.append(QStringLiteral("CAST(_p.%1 + %2 + CAST(_c.%3 AS NVARCHAR(MAX)) AS NVARCHAR(MAX)) AS %1").arg(alias, sep, colExpr));
            }
            continue;
        }
        // Regular column or expression
        anchorItems.append(item);
        if (QRegularExpression(QStringLiteral("^[A-Za-z_][A-Za-z0-9_]*$")).match(item).hasMatch())
            recursiveItems.append(QStringLiteral("_c.") + item);
        else
            recursiveItems.append(item);
    }

    rewrote = true;
    return QStringLiteral(
        "SELECT %1 FROM %2 WHERE %3\nUNION ALL\nSELECT %4 FROM %2 _c JOIN %5 _p ON _p.%6 = _c.%7")
        .arg(anchorItems.join(QStringLiteral(", ")),
             baseTable,
             rootCond,
             recursiveItems.join(QStringLiteral(", ")),
             cteName,
             priorCol,
             otherCol);
}

} // namespace

void disambiguateForeignKeyName(TableObject &tobj,
                                const QString &targetSchema,
                                DatabaseKind targetKind,
                                QHash<QString, QSet<QString>> &seenBySchema,
                                QStringList &notes,
                                DdlConversionStatus &status,
                                bool manuallyEdited) {
    if (tobj.kind != TableObjectKind::ForeignKey)
        return;
    if (migration_caps::capabilitiesFor(targetKind).constraintNamesCaseSensitive)
        return;
    const QString orig = tobj.name.trimmed();
    if (orig.isEmpty())
        return;

    const QString schemaKey = targetSchema.trimmed().toCaseFolded();
    QSet<QString> &used = seenBySchema[schemaKey];
    const QString folded = orig.toCaseFolded();
    if (!used.contains(folded)) {
        used.insert(folded);
        return;
    }

    const int maxLen = maxConstraintIdentLength(targetKind);
    for (int seq = 2; seq < 10000; ++seq) {
        const QString suffix = QStringLiteral("_%1").arg(seq);
        const QString base = orig.left(qMax(1, maxLen - suffix.size()));
        const QString candidate = base + suffix;
        const QString candFold = candidate.toCaseFolded();
        if (!used.contains(candFold)) {
            used.insert(candFold);
            tobj.name = candidate;
            addUniqueNote(notes, quesail::trText(
                QStringLiteral("目标库同 Schema 下外键约束名大小写不敏感且全局唯一，已将重名外键 %1 自动重命名为 %2"))
                .arg(orig, candidate));
            if (!manuallyEdited)
                escalateStatus(status, DdlConversionStatus::Warning);
            return;
        }
    }
}

void disambiguatePlanForeignKeyNames(MigrationTaskPlan &plan, DatabaseKind targetKind) {
    if (migration_caps::capabilitiesFor(targetKind).constraintNamesCaseSensitive)
        return;
    QHash<QString, QSet<QString>> seenBySchema;
    for (auto &obj : plan.objects) {
        if (obj.kind != MigrationObjectKind::Table)
            continue;
        const QString schema = plan.targetSchema.trimmed().isEmpty() ? obj.schema : plan.targetSchema;
        for (auto &tobj : obj.tablePlan.targetDefinition.objects) {
            disambiguateForeignKeyName(tobj, schema, targetKind, seenBySchema,
                                       obj.conversionNotes, obj.conversionStatus, obj.manuallyEdited);
        }
    }
}

void seedSchemaIndexNamespace(const QString &targetSchema,
                              const QString &relationName,
                              QHash<QString, QSet<QString>> &seenBySchema) {
    const QString rel = relationName.trimmed();
    if (rel.isEmpty())
        return;
    seenBySchema[targetSchema.trimmed().toCaseFolded()].insert(rel.toCaseFolded());
}

void disambiguateIndexName(TableObject &tobj,
                           const QString &tableName,
                           const QString &targetSchema,
                           DatabaseKind targetKind,
                           QHash<QString, QSet<QString>> &seenBySchema,
                           QStringList &notes) {
    if (tobj.kind != TableObjectKind::Index || tobj.constraint)
        return;
    if (!migration_caps::capabilitiesFor(targetKind).schemaScopedIndexNames)
        return;
    const QString orig = tobj.name.trimmed();
    if (orig.isEmpty())
        return;

    const QString schemaKey = targetSchema.trimmed().toCaseFolded();
    QSet<QString> &used = seenBySchema[schemaKey];
    const QString folded = orig.toCaseFolded();
    if (!used.contains(folded)) {
        used.insert(folded);
        return;
    }

    if (tobj.originalName.trimmed().isEmpty())
        tobj.originalName = orig;

    const int maxLen = maxConstraintIdentLength(targetKind);
    const QString tblPrefix = tableName.trimmed();
    const QString preferredBase = tblPrefix.isEmpty() ? orig : (tblPrefix + QLatin1Char('_') + orig);

    QString candidate = preferredBase.left(qMax(1, maxLen));
    if (used.contains(candidate.toCaseFolded())) {
        candidate.clear();
        for (int seq = 2; seq < 10000; ++seq) {
            const QString suffix = QStringLiteral("_%1").arg(seq);
            const QString trial = preferredBase.left(qMax(1, maxLen - suffix.size())) + suffix;
            if (!used.contains(trial.toCaseFolded())) {
                candidate = trial;
                break;
            }
        }
    }
    if (candidate.isEmpty())
        return;
    used.insert(candidate.toCaseFolded());
    tobj.name = candidate;
    addUniqueNote(notes, quesail::trText(
        QStringLiteral("目标库同 Schema 下索引名全局唯一，已将重名索引 %1 自动重命名为 %2"))
        .arg(orig, candidate));
}

QString rewriteConnectByToRecursiveCte(const QString &querySql,
                                       DatabaseKind sourceKind,
                                       DatabaseKind targetKind,
                                       QStringList &notes,
                                       DdlConversionStatus &status) {
    if (sourceKind == targetKind || querySql.trimmed().isEmpty())
        return querySql;
    if (migration_caps::capabilitiesFor(targetKind).usesPlSqlProceduralFamily)
        return querySql;
    if (!querySql.contains(QStringLiteral("CONNECT BY"), Qt::CaseInsensitive))
        return querySql;

    QString work = querySql;
    bool anyRewrote = false;

    // 1. CTE form: WITH [RECURSIVE] <name> AS ( SELECT ... START WITH ... CONNECT BY PRIOR ... )
    static const QRegularExpression withCteRx(
        QStringLiteral("(?is)\\b(WITH)(?:\\s+RECURSIVE)?\\s+([A-Za-z_][A-Za-z0-9_]*)\\s+AS\\s*\\("));
    int searchFrom = 0;
    while (true) {
        const auto wm = withCteRx.match(work, searchFrom);
        if (!wm.hasMatch())
            break;
        const int openPos = wm.capturedEnd() - 1;
        int closePos = -1;
        const QString inner = findMatchingCloseParen(work, openPos, closePos);
        if (closePos < 0)
            break;
        if (inner.contains(QStringLiteral("CONNECT BY"), Qt::CaseInsensitive)) {
            bool did = false;
            const QString rewritten = rewriteConnectBySelectBody(inner, wm.captured(2), targetKind, did);
            if (did) {
                work.replace(openPos + 1, closePos - openPos - 1, rewritten);
                if (!wm.captured(0).contains(QStringLiteral("RECURSIVE"), Qt::CaseInsensitive))
                    work.replace(wm.capturedStart(1), wm.capturedLength(1), QStringLiteral("WITH RECURSIVE"));
                anyRewrote = true;
                break;
            }
        }
        searchFrom = closePos + 1;
    }

    // 2. Standalone form: SELECT ... START WITH ... CONNECT BY PRIOR ...
    if (!anyRewrote && !work.trimmed().startsWith(QStringLiteral("WITH"), Qt::CaseInsensitive)) {
        bool did = false;
        const QString rewritten = rewriteConnectBySelectBody(work, QStringLiteral("_q_tree"), targetKind, did);
        if (did) {
            work = QStringLiteral("WITH RECURSIVE _q_tree AS (\n%1\n)\nSELECT * FROM _q_tree").arg(rewritten);
            anyRewrote = true;
        }
    }

    if (anyRewrote) {
        addUniqueNote(notes, QStringLiteral("已将层次查询 START WITH ... CONNECT BY PRIOR 语义改写为标准 ANSI WITH RECURSIVE 递归 CTE"));
        escalateStatus(status, DdlConversionStatus::Warning);
    }
    return work;
}

bool canEmitLoweredHierarchicalView(const QString &normalizedQuery, DatabaseKind targetKind) {
    if (!normalizedQuery.contains(QStringLiteral("WITH RECURSIVE"), Qt::CaseInsensitive))
        return false;
    if (normalizedQuery.contains(QStringLiteral("CONNECT BY"), Qt::CaseInsensitive) ||
        normalizedQuery.contains(QStringLiteral("SYS_CONNECT_BY_PATH"), Qt::CaseInsensitive)) {
        return false;
    }
    return isMySqlFamily(targetKind) ||
           migration_caps::capabilitiesFor(targetKind).usesPlPgSqlProceduralFamily ||
           targetKind == DatabaseKind::SQLServer;
}

} // namespace migration_qrw
} // namespace quesail
