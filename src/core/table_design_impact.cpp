#include "quesail/table_design_impact.hpp"
#include "quesail/table_partition_ddl.hpp"
#include "table_design_rename.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/i18n.hpp"
#include "quesail/sql.hpp"
#include <QHash>
#include <QSet>
#include <algorithm>

namespace quesail {
namespace {

using K = DatabaseKind;

QString canonicalColKey(DatabaseKind kind, const QString &name) {
    return tableColumnsCaseInsensitive(kind) ? name.toCaseFolded() : name;
}

bool sameIdentifier(DatabaseKind kind, const QString &left, const QString &right) {
    return canonicalColKey(kind, left) == canonicalColKey(kind, right);
}

QString unquoteTokenText(const QString &raw) {
    if (raw.size() >= 2) {
        if (raw.startsWith('"') && raw.endsWith('"')) {
            QString inner = raw.mid(1, raw.size() - 2);
            inner.replace(QStringLiteral("\"\""), QStringLiteral("\""));
            return inner;
        }
        if (raw.startsWith('`') && raw.endsWith('`')) {
            QString inner = raw.mid(1, raw.size() - 2);
            inner.replace(QStringLiteral("``"), QStringLiteral("`"));
            return inner;
        }
        if (raw.startsWith('[') && raw.endsWith(']')) {
            QString inner = raw.mid(1, raw.size() - 2);
            inner.replace(QStringLiteral("]]"), QStringLiteral("]"));
            return inner;
        }
    }
    return raw;
}

bool isQuotedTokenText(const QString &raw) {
    return raw.size() >= 2 &&
           ((raw.startsWith('"') && raw.endsWith('"')) ||
            (raw.startsWith('`') && raw.endsWith('`')) ||
            (raw.startsWith('[') && raw.endsWith(']')));
}

bool isSimpleIdentifier(const QString &name) {
    if (name.isEmpty()) return false;
    const QChar first = name.at(0);
    if (!first.isLetter() && first != QLatin1Char('_')) return false;
    for (int i = 1; i < name.size(); ++i) {
        const QChar ch = name.at(i);
        if (!ch.isLetterOrNumber() && ch != QLatin1Char('_') && ch != QLatin1Char('$')) return false;
    }
    return true;
}

QString formatReplacementToken(const QString &originalRaw, const QString &newName, DatabaseKind kind) {
    if (isQuotedTokenText(originalRaw) || !isSimpleIdentifier(newName)) {
        return quoteIdentifier(newName, kind);
    }
    return newName;
}

struct LexTokenInfo {
    sql::TokenKind kind = sql::TokenKind::Word;
    int begin = 0;
    int end = 0;
    QString raw;
    QString unquoted;
};

QVector<LexTokenInfo> lexTokens(const QString &sqlText, DatabaseKind kind) {
    QVector<LexTokenInfo> out;
    if (sqlText.isEmpty()) return out;
    const QByteArray utf8 = sqlText.toUtf8();
    const auto lexed = sql::lex(std::string_view(utf8.constData(), static_cast<std::size_t>(utf8.size())),
                                scriptDialect(kind));
    out.reserve(static_cast<int>(lexed.tokens.size()));
    for (const auto &t : lexed.tokens) {
        if (t.kind == sql::TokenKind::Comment) continue;
        const int b = static_cast<int>(t.begin);
        const int e = static_cast<int>(t.end);
        if (b < 0 || e <= b || e > utf8.size()) continue;
        LexTokenInfo info;
        info.kind = t.kind;
        info.begin = b;
        info.end = e;
        info.raw = QString::fromUtf8(utf8.constData() + b, e - b);
        info.unquoted = (t.kind == sql::TokenKind::Word || t.kind == sql::TokenKind::Identifier)
                            ? unquoteTokenText(info.raw)
                            : info.raw;
        out.push_back(std::move(info));
    }
    return out;
}

struct ChangeLookup {
    QHash<QString, QString> renamedTo; // canonical old -> new
    QSet<QString> droppedKeys;         // canonical old
    QHash<QString, QString> displayOld;
};

ChangeLookup buildChangeLookup(DatabaseKind kind, const QVector<ColumnChangeSpec> &changes) {
    ChangeLookup lookup;
    for (const auto &ch : changes) {
        const QString key = canonicalColKey(kind, ch.oldName);
        lookup.displayOld.insert(key, ch.oldName);
        if (ch.dropped) {
            lookup.droppedKeys.insert(key);
        } else if (!ch.newName.isEmpty() && !sameIdentifier(kind, ch.oldName, ch.newName)) {
            lookup.renamedTo.insert(key, ch.newName);
        }
    }
    return lookup;
}

struct ExpressionScanResult {
    QStringList hitDropped;
    QStringList hitRenamedOld;
    QString rewritten;
    bool changed = false;
};

bool isTriggerRowAlias(const QString &word) {
    return word.compare(QLatin1String("NEW"), Qt::CaseInsensitive) == 0 ||
           word.compare(QLatin1String("OLD"), Qt::CaseInsensitive) == 0 ||
           word.compare(QLatin1String("INSERTED"), Qt::CaseInsensitive) == 0 ||
           word.compare(QLatin1String("DELETED"), Qt::CaseInsensitive) == 0;
}

bool isTableContextKeyword(const QString &word) {
    static const QStringList kKeywords = {
        QStringLiteral("FROM"), QStringLiteral("JOIN"), QStringLiteral("INTO"),
        QStringLiteral("UPDATE"), QStringLiteral("TABLE"), QStringLiteral("TRIGGER"),
        QStringLiteral("CREATE"), QStringLiteral("ON"), QStringLiteral("REFERENCES"),
        QStringLiteral("BEFORE"), QStringLiteral("AFTER")};
    for (const auto &kw : kKeywords) {
        if (word.compare(kw, Qt::CaseInsensitive) == 0) return true;
    }
    return false;
}

ExpressionScanResult scanAndRewriteExpression(DatabaseKind kind,
                                              const QString &source,
                                              const ChangeLookup &lookup,
                                              const QString &tableName,
                                              bool triggerMode) {
    ExpressionScanResult res;
    res.rewritten = source;
    if (source.trimmed().isEmpty()) return res;

    const auto toks = lexTokens(source, kind);
    QVector<int> rewriteIndices;
    QSet<QString> seenDropped;
    QSet<QString> seenRenamed;

    for (int i = 0; i < toks.size(); ++i) {
        const auto &t = toks[i];
        if (t.kind != sql::TokenKind::Word && t.kind != sql::TokenKind::Identifier) continue;
        const QString colKey = canonicalColKey(kind, t.unquoted);
        const bool isDropped = lookup.droppedKeys.contains(colKey);
        const bool isRenamed = lookup.renamedTo.contains(colKey);
        if (!isDropped && !isRenamed) continue;

        // Skip function calls like col(...) unless inside UPDATE(col) in SQL Server trigger.
        const bool followedByParen =
            (i + 1 < toks.size() && toks[i + 1].kind == sql::TokenKind::Symbol && toks[i + 1].raw == QLatin1String("("));
        const bool isSqlServerUpdateFn =
            triggerMode && followedByParen && i >= 1 &&
            toks[i - 1].kind == sql::TokenKind::Symbol && toks[i - 1].raw == QLatin1String("(") &&
            i >= 2 && toks[i - 2].unquoted.compare(QLatin1String("UPDATE"), Qt::CaseInsensitive) == 0;
        if (followedByParen && !isSqlServerUpdateFn) continue;

        // Check dotted qualifier rules:
        // Accept bare identifier OR <table>.<col> OR (triggerMode: NEW/OLD/INSERTED/DELETED.<col>).
        if (i >= 2 && toks[i - 1].kind == sql::TokenKind::Symbol && toks[i - 1].raw == QLatin1String(".")) {
            const QString &qual = toks[i - 2].unquoted;
            const bool validTableQual = !tableName.isEmpty() && sameIdentifier(kind, qual, tableName);
            const bool validRowQual = triggerMode && isTriggerRowAlias(qual);
            if (!validTableQual && !validRowQual) continue;
        }
        // Skip column when followed immediately by '.' (used as qualifier, e.g. tbl.other_col).
        if (i + 1 < toks.size() && toks[i + 1].kind == sql::TokenKind::Symbol && toks[i + 1].raw == QLatin1String(".")) {
            continue;
        }
        if (triggerMode && i >= 1 && toks[i - 1].kind == sql::TokenKind::Word &&
            isTableContextKeyword(toks[i - 1].unquoted)) {
            continue;
        }

        if (isDropped) {
            const QString disp = lookup.displayOld.value(colKey, t.unquoted);
            if (!seenDropped.contains(colKey)) {
                seenDropped.insert(colKey);
                res.hitDropped.push_back(disp);
            }
        } else if (isRenamed) {
            const QString disp = lookup.displayOld.value(colKey, t.unquoted);
            if (!seenRenamed.contains(colKey)) {
                seenRenamed.insert(colKey);
                res.hitRenamedOld.push_back(disp);
            }
            rewriteIndices.push_back(i);
        }
    }

    if (!rewriteIndices.isEmpty()) {
        QByteArray utf8 = source.toUtf8();
        for (int k = rewriteIndices.size() - 1; k >= 0; --k) {
            const auto &tok = toks[rewriteIndices[k]];
            const QString colKey = canonicalColKey(kind, tok.unquoted);
            const QString newName = lookup.renamedTo.value(colKey);
            const QString rep = formatReplacementToken(tok.raw, newName, kind);
            utf8.replace(tok.begin, tok.end - tok.begin, rep.toUtf8());
        }
        res.rewritten = QString::fromUtf8(utf8);
        res.changed = (res.rewritten != source);
    }
    return res;
}

bool indexItemHasOnlySimpleColumn(DatabaseKind kind,
                                  const QString &item,
                                  const ChangeLookup &lookup,
                                  QString &matchedDropped,
                                  QString &matchedRenamed) {
    const auto toks = lexTokens(item.trimmed(), kind);
    if (toks.isEmpty()) return false;
    const auto &first = toks.front();
    if (first.kind != sql::TokenKind::Word && first.kind != sql::TokenKind::Identifier) return false;
    // If followed by '(' cleanly without preceding identifier (except e.g. col(10) prefix length in MySQL),
    // treat built-in functions carefully: extractIndexKeyColumnNames already distinguishes MySQL prefix vs functions.
    const auto extracted = extractIndexKeyColumnNames(item, kind);
    if (extracted.size() != 1) return false;
    const QString key = canonicalColKey(kind, extracted.first());
    if (lookup.droppedKeys.contains(key)) {
        matchedDropped = lookup.displayOld.value(key, extracted.first());
        return true;
    }
    if (lookup.renamedTo.contains(key)) {
        matchedRenamed = lookup.displayOld.value(key, extracted.first());
        return true;
    }
    return false;
}

QStringList splitTopLevelCommaItems(const QString &expr) {
    QStringList out;
    const QString trimmed = expr.trimmed();
    if (trimmed.isEmpty()) return out;
    int depth = 0;
    QChar quote;
    int start = 0;
    for (int i = 0; i < trimmed.size(); ++i) {
        const QChar ch = trimmed.at(i);
        if (!quote.isNull()) {
            if (ch == quote || (quote == QLatin1Char('[') && ch == QLatin1Char(']'))) {
                quote = QChar();
            }
            continue;
        }
        if (ch == QLatin1Char('\'') || ch == QLatin1Char('"') ||
            ch == QLatin1Char('`') || ch == QLatin1Char('[')) {
            quote = ch;
            continue;
        }
        if (ch == QLatin1Char('(')) ++depth;
        else if (ch == QLatin1Char(')') && depth > 0) --depth;
        else if (ch == QLatin1Char(',') && depth == 0) {
            const QString part = trimmed.mid(start, i - start).trimmed();
            if (!part.isEmpty()) out.push_back(part);
            start = i + 1;
        }
    }
    const QString tail = trimmed.mid(start).trimmed();
    if (!tail.isEmpty()) out.push_back(tail);
    return out;
}

struct IndexSyncResult {
    QStringList remainingCols;
    QStringList remainingIncl;
    QString rewrittenExpr;
    QString rewrittenPred;
    QStringList hitDropped;
    QStringList hitRenamed;
    bool colListModified = false;
    bool exprModified = false;
    bool mustDrop = false;
};

IndexSyncResult evaluateIndexSync(DatabaseKind kind,
                                  const TableObject &obj,
                                  const ChangeLookup &lookup,
                                  const QString &tableName) {
    IndexSyncResult res;
    auto pushDrop = [&](const QString &col) {
        if (!res.hitDropped.contains(col)) res.hitDropped.push_back(col);
    };
    auto pushRename = [&](const QString &col) {
        if (!res.hitRenamed.contains(col)) res.hitRenamed.push_back(col);
    };

    auto processKeyItems = [&](const QStringList &items, QStringList &outItems, bool &removedAny, bool &rewroteAny) {
        for (const auto &colExpr : items) {
            QString droppedHit, renamedHit;
            if (indexItemHasOnlySimpleColumn(kind, colExpr, lookup, droppedHit, renamedHit) && !droppedHit.isEmpty()) {
                pushDrop(droppedHit);
                removedAny = true;
                continue;
            }
            const auto scan = scanAndRewriteExpression(kind, colExpr, lookup, tableName, false);
            if (!scan.hitDropped.isEmpty()) {
                for (const auto &d : scan.hitDropped) pushDrop(d);
                removedAny = true;
                continue;
            }
            if (!scan.hitRenamedOld.isEmpty()) {
                for (const auto &r : scan.hitRenamedOld) pushRename(r);
                if (scan.changed) rewroteAny = true;
            }
            outItems.push_back(scan.changed ? scan.rewritten : colExpr);
        }
    };

    bool removedCols = false, rewroteCols = false;
    processKeyItems(obj.columns, res.remainingCols, removedCols, rewroteCols);

    const QStringList exprItems = splitTopLevelCommaItems(obj.expression);
    QStringList remainingExprItems;
    bool removedExprItem = false, rewroteExprItem = false;
    processKeyItems(exprItems, remainingExprItems, removedExprItem, rewroteExprItem);
    res.rewrittenExpr = !exprItems.isEmpty() ? remainingExprItems.join(QStringLiteral(", ")) : obj.expression;

    bool inclModified = false;
    for (const auto &incCol : obj.includedColumns) {
        const QString k = canonicalColKey(kind, incCol);
        if (lookup.droppedKeys.contains(k)) {
            pushDrop(lookup.displayOld.value(k, incCol));
            inclModified = true;
            continue;
        }
        if (lookup.renamedTo.contains(k)) {
            pushRename(lookup.displayOld.value(k, incCol));
            res.remainingIncl.push_back(lookup.renamedTo.value(k));
            inclModified = true;
        } else {
            res.remainingIncl.push_back(incCol);
        }
    }

    const auto predScan = scanAndRewriteExpression(kind, obj.predicate, lookup, tableName, false);
    for (const auto &d : predScan.hitDropped) pushDrop(d);
    for (const auto &r : predScan.hitRenamedOld) pushRename(r);
    res.rewrittenPred = predScan.changed ? predScan.rewritten : obj.predicate;

    res.colListModified = removedCols || rewroteCols || removedExprItem || inclModified;
    res.exprModified = rewroteExprItem || predScan.changed ||
                       (removedExprItem && res.rewrittenExpr != obj.expression);

    const bool hadAnyKey = !obj.columns.isEmpty() || !exprItems.isEmpty();
    const bool hasRemainingKey = !res.remainingCols.isEmpty() || !remainingExprItems.isEmpty();
    res.mustDrop = !predScan.hitDropped.isEmpty() || (hadAnyKey && !hasRemainingKey);
    return res;
}

bool referencesSelfTable(DatabaseKind kind, const TableDefinition &before, const TableObject &fk) {
    if (fk.referenceTable.isEmpty()) return false;
    if (!sameIdentifier(kind, fk.referenceTable, before.node.object)) return false;
    if (!fk.referenceSchema.isEmpty() && !before.node.schema.isEmpty() &&
        !sameIdentifier(kind, fk.referenceSchema, before.node.schema)) {
        return false;
    }
    return true;
}

QString sqlStringLiteral(QString value) {
    value.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QLatin1Char('\'') + value + QLatin1Char('\'');
}

QStringList extractIdentifierWords(const QString &sqlText, DatabaseKind kind) {
    QStringList out;
    for (const auto &t : lexTokens(sqlText, kind)) {
        if (t.kind == sql::TokenKind::Word || t.kind == sql::TokenKind::Identifier) {
            out.push_back(t.unquoted);
        }
    }
    return out;
}

bool sqlContainsIdentifier(const QString &sqlText, DatabaseKind kind, const QString &target) {
    if (target.isEmpty() || sqlText.isEmpty()) return false;
    if (!sqlText.contains(target, Qt::CaseInsensitive)) return false;
    for (const auto &w : extractIdentifierWords(sqlText, kind)) {
        if (sameIdentifier(kind, w, target)) return true;
    }
    return false;
}

QString escapeSqlLikePattern(QString value) {
    value.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
    value.replace(QLatin1Char('%'), QStringLiteral("\\%"));
    value.replace(QLatin1Char('_'), QStringLiteral("\\_"));
    return value;
}

void collectMatchingViews(DatabaseKind kind,
                          const QueryResult &vRes,
                          const QString &targetTable,
                          const QVector<QPair<QString, QString>> &changedColumns,
                          bool allowEmptyDefinition,
                          const QString &summaryFmtDrop,
                          const QString &summaryFmtRename,
                          const std::function<void(ColumnChangeImpact)> &pushUnique) {
    if (!vRes.error.isEmpty() || vRes.cancelled) return;
    for (const auto &row : vRes.rows) {
        const QString vSchema = row.value(0).toString();
        const QString vName = row.value(1).toString();
        const QString def = row.value(2).toString();
        const QString objName = vSchema.isEmpty() ? vName : (vSchema + QLatin1Char('.') + vName);
        if (def.isEmpty()) {
            if (!allowEmptyDefinition) continue;
            for (const auto &ch : changedColumns) {
                ColumnChangeImpact imp;
                imp.kind = ColumnChangeImpactKind::ExternalView;
                imp.action = ColumnChangeImpactAction::ManualReviewRequired;
                imp.ownerSchema = vSchema;
                imp.ownerTable = vName;
                imp.objectName = objName;
                imp.oldColumn = ch.first;
                imp.newColumn = ch.second;
                imp.isDrop = ch.second.isEmpty();
                imp.summary = (imp.isDrop ? summaryFmtDrop : summaryFmtRename).arg(objName, ch.first);
                pushUnique(std::move(imp));
            }
            continue;
        }
        if (!sqlContainsIdentifier(def, kind, targetTable)) continue;
        for (const auto &ch : changedColumns) {
            if (!sqlContainsIdentifier(def, kind, ch.first)) continue;
            ColumnChangeImpact imp;
            imp.kind = ColumnChangeImpactKind::ExternalView;
            imp.action = ColumnChangeImpactAction::ManualReviewRequired;
            imp.ownerSchema = vSchema;
            imp.ownerTable = vName;
            imp.objectName = objName;
            imp.oldColumn = ch.first;
            imp.newColumn = ch.second;
            imp.isDrop = ch.second.isEmpty();
            imp.summary = (imp.isDrop ? summaryFmtDrop : summaryFmtRename).arg(objName, ch.first);
            pushUnique(std::move(imp));
        }
    }
}

} // namespace

QVector<ColumnChangeSpec> detectTableColumnChanges(DatabaseKind kind,
                                                   const TableDefinition &before,
                                                   const TableDefinition &after) {
    QVector<ColumnChangeSpec> changes;
    if (!before.exists) return changes;

    for (const auto &oldCol : before.columns) {
        const auto found = std::find_if(after.columns.cbegin(), after.columns.cend(),
                                        [&](const TableColumn &cur) {
                                            return !cur.originalName.isEmpty() && cur.originalName == oldCol.name;
                                        });
        if (found == after.columns.cend()) {
            changes.push_back({oldCol.name, {}, true});
        } else if (!sameIdentifier(kind, found->name, oldCol.name)) {
            changes.push_back({oldCol.name, found->name, false});
        }
    }
    return changes;
}

TableColumnImpactReport analyzeTableColumnChangeImpacts(DatabaseKind kind,
                                                        const TableDefinition &before,
                                                        const TableDefinition &after) {
    TableColumnImpactReport report;
    const auto changes = detectTableColumnChanges(kind, before, after);
    if (changes.isEmpty() && !before.partitionSpec.enabled) return report;
    if (!changes.isEmpty()) {

    const auto lookup = buildChangeLookup(kind, changes);
    const QString tableName = before.node.object;

    // 0. Guardrail warning when column renames form a cycle (e.g. a <-> b)
    // and require temporary column names during execution.
    const auto renamePlan = design::planTableColumnRenames(kind, before.columns, after.columns);
    if (renamePlan.usesTemporaryColumn) {
        ColumnChangeImpact planImp;
        planImp.kind = ColumnChangeImpactKind::ColumnRenamePlan;
        planImp.action = ColumnChangeImpactAction::ManualReviewRequired;
        planImp.objectName = after.node.object;
        planImp.ownerSchema = after.node.schema;
        planImp.ownerTable = after.node.object;
        planImp.oldColumn = renamePlan.cycleParticipants.join(QStringLiteral(", "));
        planImp.newColumn = renamePlan.temporaryColumnNames.join(QStringLiteral(", "));
        planImp.summary = renamePlan.transactionalDdl
            ? quesail::trText(QStringLiteral("字段互换（%1）将通过临时列 %2 分步重命名（事务内执行，失败可回滚）"))
                  .arg(planImp.oldColumn, planImp.newColumn)
            : quesail::trText(QStringLiteral("字段互换（%1）将通过临时列 %2 分多条 DDL 执行；当前引擎不支持 DDL 事务，若中途失败可能残留临时列，请先核对预览 SQL 并建议在维护窗口操作"))
                  .arg(planImp.oldColumn, planImp.newColumn);
        report.impacts.push_back(std::move(planImp));
    }

    // 1. Check objects (Indexes, ForeignKeys, Checks, Triggers) from `after.objects`
    // (skipping objects the user already deleted in `after`).
    for (const auto &obj : after.objects) {
        switch (obj.kind) {
        case TableObjectKind::Index: {
            const auto idx = evaluateIndexSync(kind, obj, lookup, tableName);
            if (idx.hitDropped.isEmpty() && idx.hitRenamed.isEmpty()) break;

            ColumnChangeImpact imp;
            imp.kind = ColumnChangeImpactKind::Index;
            imp.objectName = obj.name;
            imp.ownerSchema = after.node.schema;
            imp.ownerTable = after.node.object;
            imp.beforeSnippet = !obj.expression.trimmed().isEmpty()
                                    ? obj.expression
                                    : obj.columns.join(QStringLiteral(", "));
            if (idx.mustDrop) {
                imp.action = ColumnChangeImpactAction::AutoDropObject;
                imp.isDrop = true;
                imp.oldColumn = idx.hitDropped.join(QStringLiteral(", "));
                imp.summary = obj.protectedReason.isEmpty()
                    ? quesail::trText(QStringLiteral("索引引用了已删除列 %1，保存时将先删除该索引")).arg(imp.oldColumn)
                    : quesail::trText(QStringLiteral("受保护索引引用了已删除列 %1：%2")).arg(imp.oldColumn, obj.protectedReason);
                if (!obj.protectedReason.isEmpty()) imp.action = ColumnChangeImpactAction::ManualReviewRequired;
            } else if (!idx.hitDropped.isEmpty() && idx.colListModified) {
                imp.action = ColumnChangeImpactAction::AutoUpdateColumn;
                imp.isDrop = true;
                imp.oldColumn = idx.hitDropped.join(QStringLiteral(", "));
                imp.afterSnippet = !idx.rewrittenExpr.trimmed().isEmpty()
                                       ? idx.rewrittenExpr
                                       : idx.remainingCols.join(QStringLiteral(", "));
                imp.summary = quesail::trText(QStringLiteral("复合索引将自动移除已删除列 %1")).arg(imp.oldColumn);
            } else {
                imp.action = idx.exprModified
                    ? ColumnChangeImpactAction::AutoUpdateExpression
                    : ColumnChangeImpactAction::AutoUpdateColumn;
                imp.oldColumn = idx.hitRenamed.join(QStringLiteral(", "));
                QStringList newNames;
                for (const auto &oldN : idx.hitRenamed) {
                    newNames.push_back(lookup.renamedTo.value(canonicalColKey(kind, oldN), oldN));
                }
                imp.newColumn = newNames.join(QStringLiteral(", "));
                imp.afterSnippet = !idx.rewrittenExpr.trimmed().isEmpty()
                                       ? idx.rewrittenExpr
                                       : idx.remainingCols.join(QStringLiteral(", "));
                imp.summary = quesail::trText(QStringLiteral("索引字段将自动同步重命名为 %1")).arg(imp.afterSnippet);
            }
            report.impacts.push_back(std::move(imp));
            break;
        }
        case TableObjectKind::ForeignKey: {
            QStringList hitDropped;
            QStringList hitRenamed;
            QStringList newLocalCols;
            QStringList newRefCols;
            const bool selfRef = referencesSelfTable(kind, before, obj);

            for (const auto &c : obj.columns) {
                const QString k = canonicalColKey(kind, c);
                if (lookup.droppedKeys.contains(k)) {
                    const QString d = lookup.displayOld.value(k, c);
                    if (!hitDropped.contains(d)) hitDropped.push_back(d);
                } else if (lookup.renamedTo.contains(k)) {
                    const QString d = lookup.displayOld.value(k, c);
                    if (!hitRenamed.contains(d)) hitRenamed.push_back(d);
                    newLocalCols.push_back(lookup.renamedTo.value(k));
                } else {
                    newLocalCols.push_back(c);
                }
            }
            if (selfRef) {
                for (const auto &c : obj.referenceColumns) {
                    const QString k = canonicalColKey(kind, c);
                    if (lookup.droppedKeys.contains(k)) {
                        const QString d = lookup.displayOld.value(k, c);
                        if (!hitDropped.contains(d)) hitDropped.push_back(d);
                    } else if (lookup.renamedTo.contains(k)) {
                        const QString d = lookup.displayOld.value(k, c);
                        if (!hitRenamed.contains(d)) hitRenamed.push_back(d);
                        newRefCols.push_back(lookup.renamedTo.value(k));
                    } else {
                        newRefCols.push_back(c);
                    }
                }
            } else {
                newRefCols = obj.referenceColumns;
            }

            if (hitDropped.isEmpty() && hitRenamed.isEmpty()) break;

            ColumnChangeImpact imp;
            imp.kind = ColumnChangeImpactKind::ForeignKey;
            imp.objectName = obj.name;
            imp.ownerSchema = after.node.schema;
            imp.ownerTable = after.node.object;
            imp.beforeSnippet = obj.columns.join(QStringLiteral(", "));
            if (!hitDropped.isEmpty()) {
                imp.action = ColumnChangeImpactAction::AutoDropObject;
                imp.isDrop = true;
                imp.oldColumn = hitDropped.join(QStringLiteral(", "));
                imp.summary = quesail::trText(QStringLiteral("外键引用了已删除列 %1，保存时将先删除该外键")).arg(imp.oldColumn);
            } else {
                imp.action = ColumnChangeImpactAction::AutoUpdateColumn;
                imp.oldColumn = hitRenamed.join(QStringLiteral(", "));
                QStringList newNames;
                for (const auto &oldN : hitRenamed) {
                    newNames.push_back(lookup.renamedTo.value(canonicalColKey(kind, oldN), oldN));
                }
                imp.newColumn = newNames.join(QStringLiteral(", "));
                imp.afterSnippet = newLocalCols.join(QStringLiteral(", "));
                imp.summary = quesail::trText(QStringLiteral("外键引用列将自动同步为 %1")).arg(imp.afterSnippet);
            }
            report.impacts.push_back(std::move(imp));
            break;
        }
        case TableObjectKind::Check: {
            const auto scan = scanAndRewriteExpression(kind, obj.expression, lookup, tableName, false);
            if (scan.hitDropped.isEmpty() && scan.hitRenamedOld.isEmpty()) break;

            ColumnChangeImpact imp;
            imp.kind = ColumnChangeImpactKind::Check;
            imp.objectName = obj.name;
            imp.ownerSchema = after.node.schema;
            imp.ownerTable = after.node.object;
            imp.beforeSnippet = obj.expression;
            if (!scan.hitDropped.isEmpty()) {
                imp.action = obj.protectedReason.isEmpty()
                    ? ColumnChangeImpactAction::AutoDropObject
                    : ColumnChangeImpactAction::ManualReviewRequired;
                imp.isDrop = true;
                imp.oldColumn = scan.hitDropped.join(QStringLiteral(", "));
                imp.summary = quesail::trText(QStringLiteral("CHECK 约束引用了已删除列 %1，保存时将先删除该约束")).arg(imp.oldColumn);
            } else {
                imp.action = ColumnChangeImpactAction::AutoUpdateExpression;
                imp.oldColumn = scan.hitRenamedOld.join(QStringLiteral(", "));
                QStringList newNames;
                for (const auto &oldN : scan.hitRenamedOld) {
                    newNames.push_back(lookup.renamedTo.value(canonicalColKey(kind, oldN), oldN));
                }
                imp.newColumn = newNames.join(QStringLiteral(", "));
                imp.afterSnippet = scan.rewritten;
                imp.summary = quesail::trText(QStringLiteral("CHECK 表达式将自动更新为 %1")).arg(scan.rewritten);
            }
            report.impacts.push_back(std::move(imp));
            break;
        }
        case TableObjectKind::Trigger: {
            const auto scan = scanAndRewriteExpression(kind, obj.sql, lookup, tableName, true);
            if (scan.hitDropped.isEmpty() && scan.hitRenamedOld.isEmpty()) break;

            ColumnChangeImpact imp;
            imp.kind = ColumnChangeImpactKind::Trigger;
            imp.objectName = obj.name;
            imp.ownerSchema = after.node.schema;
            imp.ownerTable = after.node.object;
            imp.beforeSnippet = obj.sql.trimmed().left(160);
            if (!scan.hitDropped.isEmpty()) {
                imp.action = ColumnChangeImpactAction::ManualReviewRequired;
                imp.isDrop = true;
                imp.oldColumn = scan.hitDropped.join(QStringLiteral(", "));
                imp.summary = quesail::trText(QStringLiteral("触发器脚本引用了已删除列 %1，请人工检查或修改触发器")).arg(imp.oldColumn);
            } else if (obj.protectedReason.isEmpty() && scan.changed) {
                imp.action = ColumnChangeImpactAction::AutoUpdateExpression;
                imp.oldColumn = scan.hitRenamedOld.join(QStringLiteral(", "));
                QStringList newNames;
                for (const auto &oldN : scan.hitRenamedOld) {
                    newNames.push_back(lookup.renamedTo.value(canonicalColKey(kind, oldN), oldN));
                }
                imp.newColumn = newNames.join(QStringLiteral(", "));
                imp.afterSnippet = scan.rewritten.trimmed().left(160);
                imp.summary = quesail::trText(QStringLiteral("触发器中的列引用将自动重命名为 %1")).arg(imp.newColumn);
            } else {
                imp.action = ColumnChangeImpactAction::ManualReviewRequired;
                imp.oldColumn = scan.hitRenamedOld.join(QStringLiteral(", "));
                imp.summary = quesail::trText(QStringLiteral("受保护触发器引用了重命名列 %1，请人工确认"))
                    .arg(imp.oldColumn);
            }
            report.impacts.push_back(std::move(imp));
            break;
        }
        }
    }

    // 2. Check generated columns on remaining columns
    for (const auto &col : after.columns) {
        if (col.generatedExpression.trimmed().isEmpty()) continue;
        const auto scan = scanAndRewriteExpression(kind, col.generatedExpression, lookup, tableName, false);
        if (scan.hitDropped.isEmpty() && scan.hitRenamedOld.isEmpty()) continue;

        ColumnChangeImpact imp;
        imp.kind = ColumnChangeImpactKind::GeneratedColumn;
        imp.objectName = col.name;
        imp.ownerSchema = after.node.schema;
        imp.ownerTable = after.node.object;
        imp.beforeSnippet = col.generatedExpression;
        if (!scan.hitDropped.isEmpty()) {
            imp.action = ColumnChangeImpactAction::ManualReviewRequired;
            imp.isDrop = true;
            imp.oldColumn = scan.hitDropped.join(QStringLiteral(", "));
            imp.summary = quesail::trText(QStringLiteral("生成列表达式引用了已删除列 %1，请修改或删除该生成列")).arg(imp.oldColumn);
        } else {
            imp.action = ColumnChangeImpactAction::AutoUpdateExpression;
            imp.oldColumn = scan.hitRenamedOld.join(QStringLiteral(", "));
            QStringList newNames;
            for (const auto &oldN : scan.hitRenamedOld) {
                newNames.push_back(lookup.renamedTo.value(canonicalColKey(kind, oldN), oldN));
            }
            imp.newColumn = newNames.join(QStringLiteral(", "));
            imp.afterSnippet = scan.rewritten;
            imp.summary = quesail::trText(QStringLiteral("生成列表达式将自动更新为 %1")).arg(scan.rewritten);
        }
        report.impacts.push_back(std::move(imp));
    }
    }

    // 3. Check partition / subpartition key columns for drop, rename, or type change
    if (before.partitionSpec.enabled) {
        QStringList pKeys = extractPartitionKeyColumns(kind, before.partitionSpec);
        if (before.partitionSpec.subpartitionStrategy != PartitionStrategy::None) {
            TablePartitionSpec sub;
            sub.keyColumns = before.partitionSpec.subpartitionColumns;
            sub.keyExpression = before.partitionSpec.subpartitionExpression;
            for (const QString& sk : extractPartitionKeyColumns(kind, sub)) {
                if (!pKeys.contains(sk, tableColumnsCaseInsensitive(kind) ? Qt::CaseInsensitive : Qt::CaseSensitive))
                    pKeys.append(sk);
            }
        }
        QSet<QString> pKeySet;
        for (const QString& pk : pKeys)
            pKeySet.insert(canonicalColKey(kind, pk));
        for (const auto& ch : changes) {
            const QString k = canonicalColKey(kind, ch.oldName);
            if (!pKeySet.contains(k))
                continue;
            ColumnChangeImpact imp;
            imp.kind = ColumnChangeImpactKind::PartitionKey;
            imp.action = ColumnChangeImpactAction::ManualReviewRequired;
            imp.ownerSchema = before.node.schema;
            imp.ownerTable = before.node.object;
            imp.objectName = ch.oldName;
            imp.oldColumn = ch.oldName;
            imp.newColumn = ch.newName;
            imp.isDrop = ch.dropped;
            imp.summary = ch.dropped
                ? quesail::trText(QStringLiteral("分区键列 %1 被删除，可能导致分区定义失效，请先迁移或重建分区表")).arg(ch.oldName)
                : quesail::trText(QStringLiteral("分区键列 %1 被重命名为 %2，需同步检查或重建分区定义")).arg(ch.oldName, ch.newName);
            report.impacts.push_back(std::move(imp));
        }
        for (const auto& bCol : before.columns) {
            const QString k = canonicalColKey(kind, bCol.name);
            if (!pKeySet.contains(k))
                continue;
            auto it = std::find_if(after.columns.cbegin(), after.columns.cend(), [&](const TableColumn& ac) {
                return sameIdentifier(kind, ac.originalName.isEmpty() ? ac.name : ac.originalName, bCol.name);
            });
            if (it != after.columns.cend() && it->type.trimmed().compare(bCol.type.trimmed(), Qt::CaseInsensitive) != 0) {
                ColumnChangeImpact imp;
                imp.kind = ColumnChangeImpactKind::PartitionKey;
                imp.action = ColumnChangeImpactAction::ManualReviewRequired;
                imp.ownerSchema = before.node.schema;
                imp.ownerTable = before.node.object;
                imp.objectName = bCol.name;
                imp.oldColumn = bCol.name;
                imp.newColumn = it->name;
                imp.beforeSnippet = bCol.type;
                imp.afterSnippet = it->type;
                imp.summary = quesail::trText(QStringLiteral("分区键列 %1 的数据类型从 %2 变更为 %3，可能影响分区路由与边界比较"))
                                  .arg(bCol.name, bCol.type, it->type);
                report.impacts.push_back(std::move(imp));
            }
        }
    }

    return report;
}

TableDefinition applyTableColumnImpactSync(DatabaseKind kind,
                                           const TableDefinition &before,
                                           const TableDefinition &after,
                                           bool dropInvalidObjects,
                                           bool updateTriggers) {
    TableDefinition synced = after;
    const auto changes = detectTableColumnChanges(kind, before, after);
    if (changes.isEmpty()) return synced;

    const auto lookup = buildChangeLookup(kind, changes);
    const QString tableName = before.node.object;

    QVector<TableObject> nextObjects;
    nextObjects.reserve(synced.objects.size());

    for (auto obj : synced.objects) {
        switch (obj.kind) {
        case TableObjectKind::Index: {
            const auto idx = evaluateIndexSync(kind, obj, lookup, tableName);
            if (idx.mustDrop && dropInvalidObjects && obj.protectedReason.isEmpty()) {
                continue;
            }
            obj.columns = idx.remainingCols;
            obj.includedColumns = idx.remainingIncl;
            if (idx.rewrittenExpr != obj.expression) obj.expression = idx.rewrittenExpr;
            if (idx.rewrittenPred != obj.predicate) obj.predicate = idx.rewrittenPred;
            nextObjects.push_back(std::move(obj));
            break;
        }
        case TableObjectKind::ForeignKey: {
            bool hitDrop = false;
            QStringList nextLocalCols;
            for (const auto &c : obj.columns) {
                const QString k = canonicalColKey(kind, c);
                if (lookup.droppedKeys.contains(k)) {
                    hitDrop = true;
                    break;
                }
                nextLocalCols.push_back(lookup.renamedTo.contains(k) ? lookup.renamedTo.value(k) : c);
            }
            QStringList nextRefCols;
            const bool selfRef = referencesSelfTable(kind, before, obj);
            if (!hitDrop && selfRef) {
                for (const auto &c : obj.referenceColumns) {
                    const QString k = canonicalColKey(kind, c);
                    if (lookup.droppedKeys.contains(k)) {
                        hitDrop = true;
                        break;
                    }
                    nextRefCols.push_back(lookup.renamedTo.contains(k) ? lookup.renamedTo.value(k) : c);
                }
            } else {
                nextRefCols = obj.referenceColumns;
            }
            if (hitDrop && dropInvalidObjects && obj.protectedReason.isEmpty()) {
                continue;
            }
            if (!hitDrop) {
                obj.columns = std::move(nextLocalCols);
                obj.referenceColumns = std::move(nextRefCols);
            }
            nextObjects.push_back(std::move(obj));
            break;
        }
        case TableObjectKind::Check: {
            const auto scan = scanAndRewriteExpression(kind, obj.expression, lookup, tableName, false);
            if (!scan.hitDropped.isEmpty() && dropInvalidObjects && obj.protectedReason.isEmpty()) {
                continue;
            }
            if (scan.hitDropped.isEmpty() && scan.changed) {
                obj.expression = scan.rewritten;
            }
            nextObjects.push_back(std::move(obj));
            break;
        }
        case TableObjectKind::Trigger: {
            if (updateTriggers && obj.protectedReason.isEmpty()) {
                const auto scan = scanAndRewriteExpression(kind, obj.sql, lookup, tableName, true);
                if (scan.hitDropped.isEmpty() && scan.changed) {
                    obj.sql = scan.rewritten;
                }
            }
            nextObjects.push_back(std::move(obj));
            break;
        }
        }
    }
    synced.objects = std::move(nextObjects);

    for (auto &col : synced.columns) {
        if (col.generatedExpression.trimmed().isEmpty()) continue;
        const auto scan = scanAndRewriteExpression(kind, col.generatedExpression, lookup, tableName, false);
        if (scan.hitDropped.isEmpty() && scan.changed) {
            col.generatedExpression = scan.rewritten;
        }
    }
    return synced;
}

QVector<ColumnChangeImpact> queryExternalColumnDependents(
    Database &db,
    const ConnectionProfile &profile,
    const CatalogNode &tableNode,
    const QVector<QPair<QString, QString>> &changedColumns,
    const Cancellation &cancel) {
    QVector<ColumnChangeImpact> out;
    if (changedColumns.isEmpty() || tableNode.object.trimmed().isEmpty()) return out;
    if (cancel && cancel->load()) return out;

    const K kind = profile.driver;
    const QString targetTable = tableNode.object;
    const QString targetSchema =
        !tableNode.schema.isEmpty() ? tableNode.schema : tableNode.database;

    auto findChange = [&](const QString &colName) -> std::optional<QPair<QString, QString>> {
        for (const auto &ch : changedColumns) {
            if (sameIdentifier(kind, ch.first, colName)) return ch;
        }
        return std::nullopt;
    };

    QueryLimits limits;
    limits.maxRows = 512;
    limits.maxBytes = 4 * 1024 * 1024;
    limits.maxCellBytes = 256 * 1024;

    QSet<QString> seen;
    auto pushUnique = [&](ColumnChangeImpact item) {
        const QString key = QString::number(int(item.kind)) + QLatin1Char('|') + item.ownerSchema +
                            QLatin1Char('.') + item.ownerTable + QLatin1Char('|') + item.objectName +
                            QLatin1Char('|') + item.oldColumn;
        if (seen.contains(key)) return;
        seen.insert(key);
        out.push_back(std::move(item));
    };

    try {
        // 1. Incoming cross-table foreign keys + 2. Views / Materialized Views
        if (kind == K::SQLite) {
            const auto tablesRes = db.execute(
                QStringLiteral("SELECT name, sql FROM sqlite_master "
                               "WHERE type='table' AND name NOT LIKE 'sqlite_%' "
                               "AND sql IS NOT NULL AND lower(sql) LIKE '%references%'"),
                limits, cancel);
            if (tablesRes.error.isEmpty() && !tablesRes.cancelled) {
                for (const auto &row : tablesRes.rows) {
                    if (cancel && cancel->load()) break;
                    const QString childTable = row.value(0).toString();
                    const QString tableSql = row.value(1).toString();
                    if (childTable.isEmpty() || sameIdentifier(kind, childTable, targetTable)) continue;
                    if (!sqlContainsIdentifier(tableSql, kind, targetTable)) continue;
                    const auto fkRes = db.execute(
                        QStringLiteral("PRAGMA foreign_key_list(") + quoteIdentifier(childTable, K::SQLite) +
                            QStringLiteral(")"),
                        limits, cancel);
                    if (!fkRes.error.isEmpty() || fkRes.cancelled) continue;
                    for (const auto &fkRow : fkRes.rows) {
                        const QString refTbl = fkRow.value(2).toString();
                        const QString childCol = fkRow.value(3).toString();
                        const QString refCol = fkRow.value(4).toString();
                        if (!sameIdentifier(kind, refTbl, targetTable)) continue;
                        if (const auto ch = findChange(refCol)) {
                            ColumnChangeImpact imp;
                            imp.kind = ColumnChangeImpactKind::ExternalForeignKey;
                            imp.action = ColumnChangeImpactAction::ManualReviewRequired;
                            imp.ownerTable = childTable;
                            imp.objectName = childTable + QLatin1Char('(') + childCol + QLatin1Char(')');
                            imp.oldColumn = ch->first;
                            imp.newColumn = ch->second;
                            imp.isDrop = ch->second.isEmpty();
                            imp.summary = imp.isDrop
                                ? quesail::trText(QStringLiteral("外部表 %1 的外键引用了被删除列 %2")).arg(childTable, ch->first)
                                : quesail::trText(QStringLiteral("外部表 %1 的外键引用了被重命名列 %2")).arg(childTable, ch->first);
                            pushUnique(std::move(imp));
                        }
                    }
                }
            }
            const auto viewsRes = db.execute(
                QStringLiteral("SELECT name, sql FROM sqlite_master WHERE type='view' AND sql IS NOT NULL"),
                limits, cancel);
            if (viewsRes.error.isEmpty() && !viewsRes.cancelled) {
                for (const auto &row : viewsRes.rows) {
                    const QString viewName = row.value(0).toString();
                    const QString viewSql = row.value(1).toString();
                    if (!sqlContainsIdentifier(viewSql, kind, targetTable)) continue;
                    for (const auto &ch : changedColumns) {
                        if (!sqlContainsIdentifier(viewSql, kind, ch.first)) continue;
                        ColumnChangeImpact imp;
                        imp.kind = ColumnChangeImpactKind::ExternalView;
                        imp.action = ColumnChangeImpactAction::ManualReviewRequired;
                        imp.ownerTable = viewName;
                        imp.objectName = viewName;
                        imp.oldColumn = ch.first;
                        imp.newColumn = ch.second;
                        imp.isDrop = ch.second.isEmpty();
                        imp.summary = imp.isDrop
                            ? quesail::trText(QStringLiteral("视图 %1 可能引用了已删除列 %2")).arg(viewName, ch.first)
                            : quesail::trText(QStringLiteral("视图 %1 可能引用了重命名列 %2")).arg(viewName, ch.first);
                        pushUnique(std::move(imp));
                    }
                }
            }
            return out;
        }

        if (usesPostgresCompatibleSql(kind)) {
            const QString schemaFilter = targetSchema.isEmpty()
                ? QStringLiteral("current_schema()")
                : sqlStringLiteral(targetSchema);
            const QString fkSql =
                QStringLiteral("SELECT n.nspname, cl.relname, c.conname, pa.attname "
                               "FROM pg_constraint c "
                               "JOIN pg_class cl ON cl.oid = c.conrelid "
                               "JOIN pg_namespace n ON n.oid = cl.relnamespace "
                               "JOIN pg_class rcl ON rcl.oid = c.confrelid "
                               "JOIN pg_namespace rn ON rn.oid = rcl.relnamespace "
                               "JOIN unnest(c.confkey) WITH ORDINALITY AS k(attnum, ord) ON true "
                               "JOIN pg_attribute pa ON pa.attrelid = rcl.oid AND pa.attnum = k.attnum "
                               "WHERE c.contype = 'f' AND c.conrelid <> c.confrelid "
                               "AND rn.nspname = ") + schemaFilter +
                QStringLiteral(" AND rcl.relname = ") + sqlStringLiteral(targetTable);
            const auto fkRes = db.execute(fkSql, limits, cancel);
            if (fkRes.error.isEmpty() && !fkRes.cancelled) {
                for (const auto &row : fkRes.rows) {
                    if (const auto ch = findChange(row.value(3).toString())) {
                        ColumnChangeImpact imp;
                        imp.kind = ColumnChangeImpactKind::ExternalForeignKey;
                        imp.action = ColumnChangeImpactAction::ManualReviewRequired;
                        imp.ownerSchema = row.value(0).toString();
                        imp.ownerTable = row.value(1).toString();
                        imp.objectName = row.value(2).toString();
                        imp.oldColumn = ch->first;
                        imp.newColumn = ch->second;
                        imp.isDrop = ch->second.isEmpty();
                        imp.summary = imp.isDrop
                            ? quesail::trText(QStringLiteral("外部表 %1.%2 的外键 %3 引用了已删除列 %4"))
                                  .arg(imp.ownerSchema, imp.ownerTable, imp.objectName, ch->first)
                            : quesail::trText(QStringLiteral("外部表 %1.%2 的外键 %3 引用了重命名列 %4"))
                                  .arg(imp.ownerSchema, imp.ownerTable, imp.objectName, ch->first);
                        pushUnique(std::move(imp));
                    }
                }
            }
            const QString viewSql =
                QStringLiteral("SELECT DISTINCT vn.nspname, v.relname, pg_get_viewdef(v.oid, true) "
                               "FROM pg_depend d "
                               "JOIN pg_rewrite rw ON rw.oid = d.objid "
                               "JOIN pg_class v ON v.oid = rw.ev_class AND v.relkind IN ('v','m') "
                               "JOIN pg_namespace vn ON vn.oid = v.relnamespace "
                               "JOIN pg_class t ON t.oid = d.refobjid "
                               "JOIN pg_namespace tn ON tn.oid = t.relnamespace "
                               "WHERE d.deptype = 'n' AND tn.nspname = ") + schemaFilter +
                QStringLiteral(" AND t.relname = ") + sqlStringLiteral(targetTable) +
                QStringLiteral(" AND v.oid <> t.oid");
            auto vRes = db.execute(viewSql, limits, cancel);
            if (!vRes.error.isEmpty() && !vRes.cancelled && !(cancel && cancel->load())) {
                vRes = db.execute(
                    QStringLiteral("SELECT schemaname, viewname, definition FROM pg_views "
                                   "WHERE schemaname NOT IN ('pg_catalog','information_schema') "
                                   "UNION ALL "
                                   "SELECT schemaname, matviewname, definition FROM pg_matviews "
                                   "WHERE schemaname NOT IN ('pg_catalog','information_schema')"),
                    limits, cancel);
            }
            collectMatchingViews(
                kind, vRes, targetTable, changedColumns, true,
                quesail::trText(QStringLiteral("视图/物化视图 %1 可能引用了已删除列 %2")),
                quesail::trText(QStringLiteral("视图/物化视图 %1 可能引用了重命名列 %2")),
                pushUnique);
            return out;
        }

        if (isMySqlFamily(kind)) {
            const QString schemaFilter = targetSchema.isEmpty()
                ? QStringLiteral("DATABASE()")
                : sqlStringLiteral(targetSchema);
            const QString fkSql =
                QStringLiteral("SELECT TABLE_SCHEMA, TABLE_NAME, CONSTRAINT_NAME, REFERENCED_COLUMN_NAME "
                               "FROM information_schema.KEY_COLUMN_USAGE "
                               "WHERE REFERENCED_TABLE_SCHEMA = ") + schemaFilter +
                QStringLiteral(" AND REFERENCED_TABLE_NAME = ") + sqlStringLiteral(targetTable) +
                QStringLiteral(" AND NOT (TABLE_SCHEMA = REFERENCED_TABLE_SCHEMA AND TABLE_NAME = REFERENCED_TABLE_NAME)");
            const auto fkRes = db.execute(fkSql, limits, cancel);
            if (fkRes.error.isEmpty() && !fkRes.cancelled) {
                for (const auto &row : fkRes.rows) {
                    if (const auto ch = findChange(row.value(3).toString())) {
                        ColumnChangeImpact imp;
                        imp.kind = ColumnChangeImpactKind::ExternalForeignKey;
                        imp.action = ColumnChangeImpactAction::ManualReviewRequired;
                        imp.ownerSchema = row.value(0).toString();
                        imp.ownerTable = row.value(1).toString();
                        imp.objectName = row.value(2).toString();
                        imp.oldColumn = ch->first;
                        imp.newColumn = ch->second;
                        imp.isDrop = ch->second.isEmpty();
                        imp.summary = imp.isDrop
                            ? quesail::trText(QStringLiteral("外部表 %1.%2 的外键 %3 引用了已删除列 %4"))
                                  .arg(imp.ownerSchema, imp.ownerTable, imp.objectName, ch->first)
                            : quesail::trText(QStringLiteral("外部表 %1.%2 的外键 %3 引用了重命名列 %4"))
                                  .arg(imp.ownerSchema, imp.ownerTable, imp.objectName, ch->first);
                        pushUnique(std::move(imp));
                    }
                }
            }
            const QString likePattern = sqlStringLiteral(
                QLatin1Char('%') + escapeSqlLikePattern(targetTable.toLower()) + QLatin1Char('%'));
            const QString viewSql =
                QStringLiteral("SELECT TABLE_SCHEMA, TABLE_NAME, VIEW_DEFINITION FROM information_schema.VIEWS "
                               "WHERE TABLE_SCHEMA = ") + schemaFilter +
                QStringLiteral(" AND LOWER(VIEW_DEFINITION) LIKE ") + likePattern +
                QStringLiteral(" ESCAPE '\\\\'");
            const auto vRes = db.execute(viewSql, limits, cancel);
            collectMatchingViews(
                kind, vRes, targetTable, changedColumns, false,
                quesail::trText(QStringLiteral("视图 %1 可能引用了已删除列 %2")),
                quesail::trText(QStringLiteral("视图 %1 可能引用了重命名列 %2")),
                pushUnique);
            return out;
        }

        if (kind == K::SQLServer) {
            const QString schemaFilter = targetSchema.isEmpty()
                ? QStringLiteral("SCHEMA_NAME()")
                : sqlStringLiteral(targetSchema);
            const QString fkSql =
                QStringLiteral("SELECT SCHEMA_NAME(pt.schema_id), pt.name, fk.name, rc.name "
                               "FROM sys.foreign_key_columns fkc "
                               "JOIN sys.foreign_keys fk ON fk.object_id = fkc.constraint_object_id "
                               "JOIN sys.tables pt ON pt.object_id = fkc.parent_object_id "
                               "JOIN sys.tables rt ON rt.object_id = fkc.referenced_object_id "
                               "JOIN sys.columns rc ON rc.object_id = rt.object_id AND rc.column_id = fkc.referenced_column_id "
                               "WHERE fkc.parent_object_id <> fkc.referenced_object_id "
                               "AND SCHEMA_NAME(rt.schema_id) = ") + schemaFilter +
                QStringLiteral(" AND rt.name = ") + sqlStringLiteral(targetTable);
            const auto fkRes = db.execute(fkSql, limits, cancel);
            if (fkRes.error.isEmpty() && !fkRes.cancelled) {
                for (const auto &row : fkRes.rows) {
                    if (const auto ch = findChange(row.value(3).toString())) {
                        ColumnChangeImpact imp;
                        imp.kind = ColumnChangeImpactKind::ExternalForeignKey;
                        imp.action = ColumnChangeImpactAction::ManualReviewRequired;
                        imp.ownerSchema = row.value(0).toString();
                        imp.ownerTable = row.value(1).toString();
                        imp.objectName = row.value(2).toString();
                        imp.oldColumn = ch->first;
                        imp.newColumn = ch->second;
                        imp.isDrop = ch->second.isEmpty();
                        imp.summary = imp.isDrop
                            ? quesail::trText(QStringLiteral("外部表 %1.%2 的外键 %3 引用了已删除列 %4"))
                                  .arg(imp.ownerSchema, imp.ownerTable, imp.objectName, ch->first)
                            : quesail::trText(QStringLiteral("外部表 %1.%2 的外键 %3 引用了重命名列 %4"))
                                  .arg(imp.ownerSchema, imp.ownerTable, imp.objectName, ch->first);
                        pushUnique(std::move(imp));
                    }
                }
            }
            const QString qualified = targetSchema.isEmpty()
                ? targetTable
                : (quoteIdentifier(targetSchema, kind) + QLatin1Char('.') + quoteIdentifier(targetTable, kind));
            const QString viewSql =
                QStringLiteral("SELECT DISTINCT SCHEMA_NAME(v.schema_id), v.name, m.definition "
                               "FROM sys.sql_expression_dependencies dep "
                               "JOIN sys.views v ON v.object_id = dep.referencing_id "
                               "LEFT JOIN sys.sql_modules m ON m.object_id = v.object_id "
                               "WHERE dep.referenced_id = OBJECT_ID(N") + sqlStringLiteral(qualified) +
                QStringLiteral(")");
            auto vRes = db.execute(viewSql, limits, cancel);
            if (!vRes.error.isEmpty() && !vRes.cancelled && !(cancel && cancel->load())) {
                vRes = db.execute(
                    QStringLiteral("SELECT SCHEMA_NAME(v.schema_id), v.name, m.definition "
                                   "FROM sys.views v JOIN sys.sql_modules m ON m.object_id = v.object_id "
                                   "WHERE m.definition IS NOT NULL"),
                    limits, cancel);
            }
            collectMatchingViews(
                kind, vRes, targetTable, changedColumns, true,
                quesail::trText(QStringLiteral("视图 %1 可能引用了已删除列 %2")),
                quesail::trText(QStringLiteral("视图 %1 可能引用了重命名列 %2")),
                pushUnique);
            return out;
        }

        if (usesOracleSql(kind) || kind == K::Dameng) {
            const bool ownerUpper = targetSchema.isEmpty() || targetSchema == targetSchema.toUpper();
            const bool tableUpper = targetTable == targetTable.toUpper();
            const QString schemaFilter = targetSchema.isEmpty()
                ? QStringLiteral("USER")
                : sqlStringLiteral(targetSchema);
            const QString ownerCond = ownerUpper
                ? (QStringLiteral("rc.OWNER = ") + schemaFilter)
                : (QStringLiteral("UPPER(rc.OWNER) = UPPER(") + schemaFilter + QLatin1Char(')'));
            const QString tableCond = tableUpper
                ? (QStringLiteral("rc.TABLE_NAME = ") + sqlStringLiteral(targetTable))
                : (QStringLiteral("UPPER(rc.TABLE_NAME) = UPPER(") + sqlStringLiteral(targetTable) + QLatin1Char(')'));
            const QString fkSql =
                QStringLiteral("SELECT c.OWNER, c.TABLE_NAME, c.CONSTRAINT_NAME, rcc.COLUMN_NAME "
                               "FROM ALL_CONSTRAINTS c "
                               "JOIN ALL_CONSTRAINTS rc ON rc.OWNER = c.R_OWNER AND rc.CONSTRAINT_NAME = c.R_CONSTRAINT_NAME "
                               "JOIN ALL_CONS_COLUMNS rcc ON rcc.OWNER = rc.OWNER AND rcc.CONSTRAINT_NAME = rc.CONSTRAINT_NAME "
                               "WHERE c.CONSTRAINT_TYPE = 'R' AND NOT (c.OWNER = rc.OWNER AND c.TABLE_NAME = rc.TABLE_NAME) "
                               "AND ") + ownerCond + QStringLiteral(" AND ") + tableCond;
            const auto fkRes = db.execute(fkSql, limits, cancel);
            if (fkRes.error.isEmpty() && !fkRes.cancelled) {
                for (const auto &row : fkRes.rows) {
                    if (const auto ch = findChange(row.value(3).toString())) {
                        ColumnChangeImpact imp;
                        imp.kind = ColumnChangeImpactKind::ExternalForeignKey;
                        imp.action = ColumnChangeImpactAction::ManualReviewRequired;
                        imp.ownerSchema = row.value(0).toString();
                        imp.ownerTable = row.value(1).toString();
                        imp.objectName = row.value(2).toString();
                        imp.oldColumn = ch->first;
                        imp.newColumn = ch->second;
                        imp.isDrop = ch->second.isEmpty();
                        imp.summary = imp.isDrop
                            ? quesail::trText(QStringLiteral("外部表 %1.%2 的外键 %3 引用了已删除列 %4"))
                                  .arg(imp.ownerSchema, imp.ownerTable, imp.objectName, ch->first)
                            : quesail::trText(QStringLiteral("外部表 %1.%2 的外键 %3 引用了重命名列 %4"))
                                  .arg(imp.ownerSchema, imp.ownerTable, imp.objectName, ch->first);
                        pushUnique(std::move(imp));
                    }
                }
            }
            const QString depOwnerCond = ownerUpper
                ? (QStringLiteral("d.REFERENCED_OWNER = ") + schemaFilter)
                : (QStringLiteral("UPPER(d.REFERENCED_OWNER) = UPPER(") + schemaFilter + QLatin1Char(')'));
            const QString depTableCond = tableUpper
                ? (QStringLiteral("d.REFERENCED_NAME = ") + sqlStringLiteral(targetTable))
                : (QStringLiteral("UPPER(d.REFERENCED_NAME) = UPPER(") + sqlStringLiteral(targetTable) + QLatin1Char(')'));
            const QString viewSql =
                QStringLiteral("SELECT d.OWNER, d.NAME, v.TEXT "
                               "FROM ALL_DEPENDENCIES d "
                               "LEFT JOIN ALL_VIEWS v ON v.OWNER = d.OWNER AND v.VIEW_NAME = d.NAME "
                               "WHERE d.TYPE IN ('VIEW', 'MATERIALIZED VIEW') "
                               "AND d.REFERENCED_TYPE = 'TABLE' AND ") +
                depOwnerCond + QStringLiteral(" AND ") + depTableCond;
            auto vRes = db.execute(viewSql, limits, cancel);
            if (!vRes.error.isEmpty() && !vRes.cancelled && !(cancel && cancel->load())) {
                vRes = db.execute(
                    QStringLiteral("SELECT OWNER, VIEW_NAME, TEXT FROM ALL_VIEWS WHERE ") +
                        (ownerUpper ? (QStringLiteral("OWNER = ") + schemaFilter)
                                    : (QStringLiteral("UPPER(OWNER) = UPPER(") + schemaFilter + QLatin1Char(')'))),
                    limits, cancel);
            }
            collectMatchingViews(
                kind, vRes, targetTable, changedColumns, true,
                quesail::trText(QStringLiteral("视图 %1 可能引用了已删除列 %2")),
                quesail::trText(QStringLiteral("视图 %1 可能引用了重命名列 %2")),
                pushUnique);
            return out;
        }
    } catch (...) {
        return out;
    }

    return out;
}

} // namespace quesail
