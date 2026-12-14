#include "quesail/ai_rag_advisor.hpp"
#include "quesail/i18n.hpp"

#include <QDate>
#include <QDateTime>
#include <QMetaType>
#include <QRegularExpression>
#include <QSet>
#include <algorithm>
#include <cmath>

namespace quesail {

namespace {

constexpr quint8 kFieldTableName = 1 << 0;
constexpr quint8 kFieldComment   = 1 << 1;
constexpr quint8 kFieldColumns   = 1 << 2;
constexpr quint8 kFieldSchema    = 1 << 3;
constexpr quint8 kFieldFkTarget  = 1 << 4;

constexpr int kMaxQueryTokens = 64;
constexpr int kMaxPromptTitleChars = 64;

bool isCjkChar(QChar ch) {
    const ushort u = ch.unicode();
    return (u >= 0x4E00 && u <= 0x9FFF) ||
           (u >= 0x3400 && u <= 0x4DBF) ||
           (u >= 0xF900 && u <= 0xFAFF);
}

bool isAsciiAlphaNum(QChar ch) {
    const ushort u = ch.unicode();
    return (u >= 'a' && u <= 'z') || (u >= 'A' && u <= 'Z') || (u >= '0' && u <= '9');
}

// Tokenizes English snake_case / camelCase identifiers and CJK character bigrams.
QStringList tokenizeText(const QString &text) {
    QStringList tokens;
    QSet<QString> seen;

    auto emitToken = [&](const QString &raw) {
        const QString lower = raw.toLower();
        if (lower.isEmpty())
            return;
        if (lower.size() == 1 && isAsciiAlphaNum(lower.at(0)))
            return;
        if (!seen.contains(lower)) {
            seen.insert(lower);
            tokens.append(lower);
        }
    };

    const int n = text.size();
    int i = 0;
    while (i < n) {
        const QChar ch = text.at(i);
        if (isCjkChar(ch)) {
            int j = i;
            while (j < n && isCjkChar(text.at(j)))
                ++j;
            const int len = j - i;
            if (len == 1) {
                emitToken(text.mid(i, 1));
            } else {
                for (int k = i; k + 1 < j; ++k)
                    emitToken(text.mid(k, 2));
                if (len <= 4)
                    emitToken(text.mid(i, len));
            }
            i = j;
            continue;
        }

        if (isAsciiAlphaNum(ch)) {
            int j = i;
            while (j < n && isAsciiAlphaNum(text.at(j)))
                ++j;
            const QString word = text.mid(i, j - i);
            emitToken(word);

            // Split camelCase / PascalCase / ACRONYMWord boundaries.
            int subStart = 0;
            for (int k = 1; k < word.size(); ++k) {
                const QChar prev = word.at(k - 1);
                const QChar curr = word.at(k);
                const bool prevLowerOrDigit = prev.isLower() || prev.isDigit();
                const bool nextLower = (k + 1 < word.size()) && word.at(k + 1).isLower();
                if ((prevLowerOrDigit && curr.isUpper()) ||
                    (prev.isUpper() && curr.isUpper() && nextLower)) {
                    emitToken(word.mid(subStart, k - subStart));
                    subStart = k;
                }
            }
            if (subStart > 0)
                emitToken(word.mid(subStart));

            i = j;
            continue;
        }

        ++i;
    }

    return tokens;
}

void indexFieldTokens(const QString &text, quint8 fieldBit, QHash<QString, quint8> &outMask) {
    if (text.isEmpty())
        return;
    const QStringList toks = tokenizeText(text);
    for (const QString &tok : toks)
        outMask[tok] = static_cast<quint8>(outMask.value(tok, 0) | fieldBit);
}

double fieldWeightForMask(quint8 mask) {
    double w = 0.0;
    if (mask & kFieldTableName) w += 8.0;
    if (mask & kFieldComment)   w += 5.0;
    if (mask & kFieldColumns)   w += 3.0;
    if (mask & kFieldSchema)    w += 1.5;
    if (mask & kFieldFkTarget)  w += 1.5;
    return w;
}

QString stripSqlComments(const QString &sql) {
    QString out;
    out.reserve(sql.size());
    const int n = sql.size();
    bool inSingle = false;
    bool inDouble = false;
    for (int i = 0; i < n; ++i) {
        const QChar c = sql.at(i);
        const QChar next = (i + 1 < n) ? sql.at(i + 1) : QChar();
        if (!inSingle && !inDouble) {
            if (c == QLatin1Char('-') && next == QLatin1Char('-')) {
                while (i < n && sql.at(i) != QLatin1Char('\n'))
                    ++i;
                out.append(QLatin1Char(' '));
                continue;
            }
            if (c == QLatin1Char('/') && next == QLatin1Char('*')) {
                i += 2;
                while (i + 1 < n && !(sql.at(i) == QLatin1Char('*') && sql.at(i + 1) == QLatin1Char('/')))
                    ++i;
                ++i;
                out.append(QLatin1Char(' '));
                continue;
            }
            if (c == QLatin1Char('\''))
                inSingle = true;
            else if (c == QLatin1Char('"'))
                inDouble = true;
            out.append(c);
        } else if (inSingle) {
            out.append(c);
            if (c == QLatin1Char('\'')) {
                if (next == QLatin1Char('\'')) {
                    out.append(next);
                    ++i;
                } else {
                    inSingle = false;
                }
            }
        } else {
            out.append(c);
            if (c == QLatin1Char('"'))
                inDouble = false;
        }
    }
    return out;
}

QString maskSqlStringsAndComments(const QString &sql) {
    const QString noComments = stripSqlComments(sql);
    QString out;
    out.reserve(noComments.size());
    const int n = noComments.size();
    bool inSingle = false;
    for (int i = 0; i < n; ++i) {
        const QChar c = noComments.at(i);
        if (!inSingle) {
            if (c == QLatin1Char('\'')) {
                inSingle = true;
                out.append(QStringLiteral("''"));
            } else {
                out.append(c);
            }
        } else {
            if (c == QLatin1Char('\'')) {
                if (i + 1 < n && noComments.at(i + 1) == QLatin1Char('\''))
                    ++i;
                else
                    inSingle = false;
            }
        }
    }
    return out;
}

QString extractFirstFromTable(const QString &maskedSql) {
    static const QRegularExpression re(
        QStringLiteral("\\bFROM\\s+([`\"\\[]?[A-Za-z_][A-Za-z0-9_$.`\"\\]]*)"),
        QRegularExpression::CaseInsensitiveOption);
    const auto match = re.match(maskedSql);
    if (!match.hasMatch())
        return QStringLiteral("target_table");
    QString tbl = match.captured(1);
    tbl.remove(QLatin1Char('`'));
    tbl.remove(QLatin1Char('"'));
    tbl.remove(QLatin1Char('['));
    tbl.remove(QLatin1Char(']'));
    return tbl.isEmpty() ? QStringLiteral("target_table") : tbl;
}

QString extractFirstWhereColumn(const QString &maskedSql) {
    static const QRegularExpression re(
        QStringLiteral("\\bWHERE\\s+(?:[A-Za-z_][A-Za-z0-9_]*\\s*\\(\\s*)?([A-Za-z_][A-Za-z0-9_.]*)"),
        QRegularExpression::CaseInsensitiveOption);
    const auto match = re.match(maskedSql);
    if (!match.hasMatch())
        return QStringLiteral("filter_col");
    QString col = match.captured(1);
    const int dot = col.lastIndexOf(QLatin1Char('.'));
    if (dot >= 0 && dot + 1 < col.size())
        col = col.mid(dot + 1);
    return col.isEmpty() ? QStringLiteral("filter_col") : col;
}

QString limitClauseForDialect(DatabaseKind dialect, int limitRows) {
    if (dialect == DatabaseKind::SQLServer)
        return QStringLiteral("SELECT TOP %1 ...").arg(limitRows);
    if (usesOracleSql(dialect) || dialect == DatabaseKind::Db2)
        return QStringLiteral("FETCH FIRST %1 ROWS ONLY").arg(limitRows);
    return QStringLiteral("LIMIT %1").arg(limitRows);
}

int severityRank(const QString &severity) {
    if (severity == QLatin1String("high"))
        return 0;
    if (severity == QLatin1String("medium"))
        return 1;
    return 2;
}

bool isNumericVariant(const QVariant &v) {
    if (!v.isValid() || v.isNull())
        return false;
    const int tid = v.userType();
    switch (tid) {
    case QMetaType::Int:
    case QMetaType::UInt:
    case QMetaType::LongLong:
    case QMetaType::ULongLong:
    case QMetaType::Double:
    case QMetaType::Float:
    case QMetaType::Short:
    case QMetaType::UShort:
    case QMetaType::Long:
    case QMetaType::ULong:
        return true;
    case QMetaType::QString: {
        const QString s = v.toString().trimmed();
        if (s.isEmpty())
            return false;
        bool ok = false;
        s.toDouble(&ok);
        return ok;
    }
    default:
        return false;
    }
}

bool isTemporalVariant(const QVariant &v) {
    if (!v.isValid() || v.isNull())
        return false;
    const int tid = v.userType();
    if (tid == QMetaType::QDate || tid == QMetaType::QDateTime || tid == QMetaType::QTime)
        return true;
    if (tid == QMetaType::QString) {
        static const QRegularExpression isoDateRe(
            QStringLiteral("^\\d{4}[-/]\\d{1,2}([-/]\\d{1,2})?([T\\s]\\d{1,2}:\\d{2}(:\\d{2})?)?$"));
        return isoDateRe.match(v.toString().trimmed()).hasMatch();
    }
    return false;
}

bool nameLooksTemporal(const QString &colNameLower) {
    static const QStringList kDateHints = {
        QStringLiteral("date"), QStringLiteral("time"), QStringLiteral("day"),
        QStringLiteral("month"), QStringLiteral("year"), QStringLiteral("week"),
        QStringLiteral("hour"), QStringLiteral("created"), QStringLiteral("updated"),
        QStringLiteral("timestamp"), QStringLiteral("_at"), QStringLiteral("_dt"),
        QStringLiteral("日期"), QStringLiteral("时间"), QStringLiteral("月份"),
        QStringLiteral("年份"), QStringLiteral("天")
    };
    for (const QString &hint : kDateHints) {
        if (colNameLower.contains(hint))
            return true;
    }
    return false;
}

bool nameLooksId(const QString &colNameLower) {
    return colNameLower == QLatin1String("id") ||
           colNameLower.endsWith(QLatin1String("_id")) ||
           colNameLower.endsWith(QLatin1String("id"));
}

bool nameLooksMetric(const QString &colNameLower) {
    static const QStringList kMetricHints = {
        QStringLiteral("amount"), QStringLiteral("total"), QStringLiteral("sum"),
        QStringLiteral("count"), QStringLiteral("cnt"), QStringLiteral("qty"),
        QStringLiteral("quantity"), QStringLiteral("price"), QStringLiteral("revenue"),
        QStringLiteral("sales"), QStringLiteral("profit"), QStringLiteral("cost"),
        QStringLiteral("latency"), QStringLiteral("duration"), QStringLiteral("elapsed"),
        QStringLiteral("rate"), QStringLiteral("ratio"), QStringLiteral("score"),
        QStringLiteral("value"), QStringLiteral("size"), QStringLiteral("bytes"),
        QStringLiteral("金额"), QStringLiteral("总额"), QStringLiteral("数量"),
        QStringLiteral("销量"), QStringLiteral("耗时"), QStringLiteral("占比"),
        QStringLiteral("收入"), QStringLiteral("费用")
    };
    for (const QString &hint : kMetricHints) {
        if (colNameLower.contains(hint))
            return true;
    }
    return false;
}

bool containsAnyKeyword(const QString &textLower, const QStringList &keywords) {
    for (const QString &kw : keywords) {
        if (textLower.contains(kw))
            return true;
    }
    return false;
}

} // namespace

void SchemaRagIndex::addEntryInternal(const SchemaRagEntry &entry, const QStringList &extraCommentTexts) {
    const int idx = static_cast<int>(entries_.size());
    entries_.append(entry);

    QHash<QString, quint8> tokenMasks;
    indexFieldTokens(entry.tableName, kFieldTableName, tokenMasks);
    if (!entry.qualifiedName.isEmpty() && entry.qualifiedName != entry.tableName)
        indexFieldTokens(entry.qualifiedName, kFieldTableName, tokenMasks);
    indexFieldTokens(entry.comment, kFieldComment, tokenMasks);
    indexFieldTokens(entry.schema, kFieldSchema, tokenMasks);
    for (const QString &col : entry.columns)
        indexFieldTokens(col, kFieldColumns, tokenMasks);
    for (const QString &fk : entry.foreignKeyTargets)
        indexFieldTokens(fk, kFieldFkTarget, tokenMasks);
    for (const QString &extra : extraCommentTexts)
        indexFieldTokens(extra, kFieldColumns, tokenMasks);

    for (auto it = tokenMasks.cbegin(); it != tokenMasks.cend(); ++it)
        postings_[it.key()].append(Posting{idx, it.value()});
}

void SchemaRagIndex::addTable(const SchemaRagEntry &entry) {
    SchemaRagEntry normalized = entry;
    if (normalized.tableName.isEmpty() && !normalized.qualifiedName.isEmpty()) {
        const int dot = normalized.qualifiedName.lastIndexOf(QLatin1Char('.'));
        normalized.tableName = (dot >= 0) ? normalized.qualifiedName.mid(dot + 1) : normalized.qualifiedName;
        if (dot > 0 && normalized.schema.isEmpty())
            normalized.schema = normalized.qualifiedName.left(dot);
    }
    if (normalized.qualifiedName.isEmpty()) {
        normalized.qualifiedName = normalized.schema.isEmpty()
            ? normalized.tableName
            : (normalized.schema + QLatin1Char('.') + normalized.tableName);
    }
    addEntryInternal(normalized, {});
}

void SchemaRagIndex::addTableDefinition(const TableDefinition &def) {
    SchemaRagEntry entry;
    entry.schema = def.node.schema.isEmpty() ? def.node.database : def.node.schema;
    entry.tableName = def.node.name.isEmpty() ? def.node.object : def.node.name;
    entry.qualifiedName = entry.schema.isEmpty()
        ? entry.tableName
        : (entry.schema + QLatin1Char('.') + entry.tableName);
    entry.comment = def.comment.isEmpty() ? def.node.comment : def.comment;

    QStringList columnComments;
    entry.columns.reserve(def.columns.size());
    for (const TableColumn &col : def.columns) {
        if (!col.name.isEmpty())
            entry.columns.append(col.name);
        if (!col.comment.isEmpty())
            columnComments.append(col.comment);
    }

    QSet<QString> seenFks;
    for (const TableObject &obj : def.objects) {
        if (obj.kind != TableObjectKind::ForeignKey || obj.referenceTable.isEmpty())
            continue;
        const QString target = obj.referenceSchema.isEmpty()
            ? obj.referenceTable
            : (obj.referenceSchema + QLatin1Char('.') + obj.referenceTable);
        if (!seenFks.contains(target)) {
            seenFks.insert(target);
            entry.foreignKeyTargets.append(target);
        }
    }

    addEntryInternal(entry, columnComments);
}

qsizetype SchemaRagIndex::size() const {
    return entries_.size();
}

void SchemaRagIndex::clear() {
    entries_.clear();
    postings_.clear();
}

QVector<SchemaRagHit> SchemaRagIndex::search(const QString &query, int topK) const {
    if (topK <= 0 || entries_.isEmpty())
        return {};

    QStringList qTokens = tokenizeText(query);
    if (qTokens.isEmpty())
        return {};
    if (qTokens.size() > kMaxQueryTokens)
        qTokens = qTokens.mid(0, kMaxQueryTokens);

    struct Accumulator {
        double score = 0.0;
        QStringList matchedTerms;
    };

    QHash<int, Accumulator> candidates;
    const double totalDocs = static_cast<double>(entries_.size());

    for (const QString &tok : qTokens) {
        const auto postIt = postings_.constFind(tok);
        if (postIt == postings_.constEnd())
            continue;
        const QVector<Posting> &plist = postIt.value();
        const double idf = std::log(1.0 + totalDocs / (1.0 + static_cast<double>(plist.size())));
        for (const Posting &p : plist) {
            Accumulator &acc = candidates[p.entryIndex];
            acc.score += idf * fieldWeightForMask(p.fieldMask);
            if (!acc.matchedTerms.contains(tok))
                acc.matchedTerms.append(tok);
        }
    }

    if (candidates.isEmpty())
        return {};

    const QString queryLower = query.trimmed().toLower();
    QVector<SchemaRagHit> hits;
    hits.reserve(candidates.size());

    for (auto it = candidates.cbegin(); it != candidates.cend(); ++it) {
        const SchemaRagEntry &entry = entries_.at(it.key());
        double score = it.value().score;

        const double coverage = static_cast<double>(it.value().matchedTerms.size()) /
                                static_cast<double>(qTokens.size());
        score *= (1.0 + 0.35 * coverage);

        const QString tLower = entry.tableName.toLower();
        const QString qNameLower = entry.qualifiedName.toLower();
        if (!tLower.isEmpty() && (queryLower == tLower || queryLower == qNameLower)) {
            score += 20.0;
        } else if (!tLower.isEmpty() && queryLower.contains(tLower)) {
            score += 8.0;
        }

        hits.append(SchemaRagHit{entry, score, it.value().matchedTerms});
    }

    std::sort(hits.begin(), hits.end(), [](const SchemaRagHit &a, const SchemaRagHit &b) {
        if (a.score != b.score)
            return a.score > b.score;
        if (a.matchedTerms.size() != b.matchedTerms.size())
            return a.matchedTerms.size() > b.matchedTerms.size();
        return a.entry.qualifiedName < b.entry.qualifiedName;
    });

    if (hits.size() > topK)
        hits.resize(topK);
    return hits;
}

QString formatRagContextForPrompt(const QVector<SchemaRagHit> &hits, int maxChars) {
    if (maxChars <= 0 || hits.isEmpty())
        return {};

    QString out;
    out.reserve(qMin(maxChars, 4096));

    for (const SchemaRagHit &hit : hits) {
        const SchemaRagEntry &e = hit.entry;
        const QString name = e.qualifiedName.isEmpty() ? e.tableName : e.qualifiedName;
        QString block = QStringLiteral("- TABLE %1").arg(name);
        if (!e.comment.isEmpty())
            block += QStringLiteral(" -- %1").arg(e.comment);
        block += QLatin1Char('\n');
        if (!e.columns.isEmpty()) {
            QStringList cols = e.columns;
            if (cols.size() > 32) {
                cols = cols.mid(0, 32);
                cols.append(QStringLiteral("..."));
            }
            block += QStringLiteral("  columns: %1\n").arg(cols.join(QStringLiteral(", ")));
        }
        if (!e.foreignKeyTargets.isEmpty()) {
            block += QStringLiteral("  fk_targets: %1\n")
                         .arg(e.foreignKeyTargets.join(QStringLiteral(", ")));
        }

        if (out.size() + block.size() > maxChars) {
            if (out.isEmpty())
                return block.left(maxChars);
            break;
        }
        out += block;
    }

    return out;
}

QVector<SlowSqlSuggestion> analyzeSlowSql(const QString &sql,
                                          const QString &explainPlanText,
                                          qint64 elapsedMs,
                                          DatabaseKind dialect) {
    QVector<SlowSqlSuggestion> suggestions;
    const QString noCommentsSql = stripSqlComments(sql);
    const QString maskedSql = maskSqlStringsAndComments(sql);
    const QString table = extractFirstFromTable(maskedSql);
    const QString whereCol = extractFirstWhereColumn(maskedSql);

    // 1. SELECT * detection
    {
        static const QRegularExpression selectStarRe(
            QStringLiteral("\\bSELECT\\s+(?:DISTINCT\\s+)?(?:[A-Za-z_][A-Za-z0-9_]*\\.)?\\*"),
            QRegularExpression::CaseInsensitiveOption);
        if (selectStarRe.match(maskedSql).hasMatch()) {
            suggestions.append(SlowSqlSuggestion{
                QStringLiteral("medium"),
                QStringLiteral("避免使用 SELECT * 全列读取"),
                QStringLiteral("SELECT * 会读取不需要的大字段并阻止覆盖索引（Covering Index）生效，增加网络与 I/O 开销。"),
                QStringLiteral("SELECT id, %1 FROM %2 WHERE ...;").arg(whereCol, table)
            });
        }
    }

    // 2. Full table scan detection from EXPLAIN plan (Seq Scan / MySQL ALL / TABLE ACCESS FULL)
    {
        static const QRegularExpression fullScanRe(
            QStringLiteral("(?:Seq\\s+Scan|Parallel\\s+Seq\\s+Scan|TABLE\\s+ACCESS\\s+FULL|"
                           "SCAN\\s+TABLE|Table\\s+scan|\\btype\\s*[:=]\\s*\"?ALL\"?|\\|\\s*ALL\\s*\\|)"),
            QRegularExpression::CaseInsensitiveOption);
        if (fullScanRe.match(explainPlanText).hasMatch()) {
            suggestions.append(SlowSqlSuggestion{
                QStringLiteral("high"),
                QStringLiteral("执行计划存在全表扫描（Seq Scan / ALL）"),
                QStringLiteral("执行计划显示优化器进行了全表扫描，数据量大时耗时呈线性增长，建议为高频过滤列补充合适索引。"),
                QStringLiteral("CREATE INDEX idx_%1_%2 ON %1 (%2);")
                    .arg(QString(table).replace(QLatin1Char('.'), QLatin1Char('_')), whereCol)
            });
        }
    }

    // 3. Leading wildcard LIKE '%...' or ILIKE '%...'
    {
        static const QRegularExpression leadingWildcardRe(
            QStringLiteral("\\b(?:I?LIKE)\\s+(?:N)?'[%_]"),
            QRegularExpression::CaseInsensitiveOption);
        if (leadingWildcardRe.match(noCommentsSql).hasMatch()) {
            QString rewrite;
            if (usesPostgresCompatibleSql(dialect)) {
                rewrite = QStringLiteral("CREATE EXTENSION IF NOT EXISTS pg_trgm;\n"
                                         "CREATE INDEX idx_%1_trgm ON %1 USING gin (%2 gin_trgm_ops);")
                              .arg(QString(table).replace(QLatin1Char('.'), QLatin1Char('_')), whereCol);
            } else if (isMySqlFamily(dialect)) {
                rewrite = quesail::trText(QStringLiteral("-- 若仅需前缀匹配可改为:\n"
                                         "SELECT ... FROM %1 WHERE %2 LIKE 'keyword%';\n"
                                         "-- 或建立全文索引: ALTER TABLE %1 ADD FULLTEXT INDEX ft_%2 (%2);"))
                              .arg(table, whereCol);
            } else {
                rewrite = QStringLiteral("SELECT ... FROM %1 WHERE %2 LIKE 'keyword%';").arg(table, whereCol);
            }
            suggestions.append(SlowSqlSuggestion{
                QStringLiteral("high"),
                QStringLiteral("前导通配符 LIKE '%...' 导致索引失效"),
                QStringLiteral("以 % 或 _ 开头的模糊匹配无法利用 B-Tree 索引有序前缀，只能触发全表或全索引扫描。"),
                rewrite
            });
        }
    }

    // 4. Function-wrapped column predicate in WHERE / AND / OR
    {
        static const QRegularExpression funcPredRe(
            QStringLiteral("\\b(?:WHERE|AND|OR)\\s+(?:NOT\\s+)?([A-Za-z_][A-Za-z0-9_]*)\\s*\\(\\s*([A-Za-z_][A-Za-z0-9_.]*)[^)]*\\)\\s*(?:=|!=|<>|<=?|>=?|\\bLIKE\\b|\\bIN\\b|\\bBETWEEN\\b)"),
            QRegularExpression::CaseInsensitiveOption);
        const auto match = funcPredRe.match(maskedSql);
        if (match.hasMatch()) {
            const QString fn = match.captured(1);
            const QString col = match.captured(2);
            suggestions.append(SlowSqlSuggestion{
                QStringLiteral("high"),
                quesail::trText(QStringLiteral("过滤列被函数包裹（%1(%2)）导致索引不可用")).arg(fn, col),
                QStringLiteral("对索引列套用标量函数属于非 SARGable 谓词，优化器通常无法直接使用列上的 B-Tree 索引。"),
                quesail::trText(QStringLiteral("-- 改写为范围条件或创建表达式索引:\n"
                               "SELECT ... FROM %1 WHERE %2 >= '2026-01-01' AND %2 < '2026-01-02';"))
                    .arg(table, col)
            });
        }
    }

    // 5. OR across potentially unindexed / different columns in WHERE
    {
        static const QRegularExpression orPredicateRe(
            QStringLiteral("\\bWHERE\\b[\\s\\S]*\\b([A-Za-z_][A-Za-z0-9_.]*)\\s*(?:=|LIKE)\\s*[^\\s;]+\\s+OR\\s+([A-Za-z_][A-Za-z0-9_.]*)\\s*(?:=|LIKE)"),
            QRegularExpression::CaseInsensitiveOption);
        const auto match = orPredicateRe.match(maskedSql);
        if (match.hasMatch()) {
            const QString colA = match.captured(1);
            const QString colB = match.captured(2);
            if (colA.compare(colB, Qt::CaseInsensitive) == 0) {
                suggestions.append(SlowSqlSuggestion{
                    QStringLiteral("medium"),
                    QStringLiteral("同列 OR 条件可合并为 IN 列表"),
                    QStringLiteral("同一列使用多个 OR 条件可简化为 IN (...)，表达更清晰且便于优化器评估范围扫描。"),
                    QStringLiteral("SELECT ... FROM %1 WHERE %2 IN (...);").arg(table, colA)
                });
            } else {
                suggestions.append(SlowSqlSuggestion{
                    QStringLiteral("medium"),
                    quesail::trText(QStringLiteral("跨列 OR 条件（%1 / %2）可能导致索引退化")).arg(colA, colB),
                    QStringLiteral("跨不同列的 OR 条件常迫使优化器放弃单列索引而退化为全表扫描，可拆分为 UNION ALL。"),
                    QStringLiteral("SELECT ... FROM %1 WHERE %2 = ...\nUNION ALL\nSELECT ... FROM %1 WHERE %3 = ...;")
                        .arg(table, colA, colB)
                });
            }
        }
    }

    // 6. High sort cost / Using filesort
    {
        static const QRegularExpression filesortRe(
            QStringLiteral("(?:Using\\s+filesort|Sort\\s+Method:\\s*external|external\\s+merge\\s+Disk)"),
            QRegularExpression::CaseInsensitiveOption);
        static const QRegularExpression orderByRe(
            QStringLiteral("\\bORDER\\s+BY\\s+([A-Za-z_][A-Za-z0-9_.]*)"),
            QRegularExpression::CaseInsensitiveOption);
        const bool hasFilesort = filesortRe.match(explainPlanText).hasMatch();
        const auto orderMatch = orderByRe.match(maskedSql);
        if (hasFilesort) {
            const QString orderCol = orderMatch.hasMatch() ? orderMatch.captured(1) : QStringLiteral("sort_col");
            suggestions.append(SlowSqlSuggestion{
                QStringLiteral("medium"),
                QStringLiteral("排序开销过高（Using filesort / 外部排序）"),
                QStringLiteral("排序未命中索引有序性，需在内存或磁盘临时文件中额外排序，可通过联合索引消除 filesort。"),
                QStringLiteral("CREATE INDEX idx_%1_filter_sort ON %1 (%2, %3);")
                    .arg(QString(table).replace(QLatin1Char('.'), QLatin1Char('_')), whereCol, orderCol)
            });
        }
    }

    // 7. Missing LIMIT on unbounded SELECT
    {
        static const QRegularExpression isSelectRe(
            QStringLiteral("^\\s*(?:WITH\\b[\\s\\S]*\\b)?SELECT\\b"),
            QRegularExpression::CaseInsensitiveOption);
        static const QRegularExpression hasLimitRe(
            QStringLiteral("\\b(?:LIMIT|TOP|ROWNUM|FETCH\\s+(?:FIRST|NEXT))\\b"),
            QRegularExpression::CaseInsensitiveOption);
        static const QRegularExpression isScalarAggRe(
            QStringLiteral("\\bSELECT\\s+(?:COUNT|SUM|AVG|MIN|MAX)\\s*\\("),
            QRegularExpression::CaseInsensitiveOption);
        static const QRegularExpression hasGroupByRe(
            QStringLiteral("\\bGROUP\\s+BY\\b"),
            QRegularExpression::CaseInsensitiveOption);

        const bool pureScalarAggregate = isScalarAggRe.match(maskedSql).hasMatch() &&
                                         !hasGroupByRe.match(maskedSql).hasMatch();
        if (isSelectRe.match(maskedSql).hasMatch() &&
            !hasLimitRe.match(maskedSql).hasMatch() &&
            !pureScalarAggregate) {
            suggestions.append(SlowSqlSuggestion{
                elapsedMs >= 500 ? QStringLiteral("medium") : QStringLiteral("info"),
                QStringLiteral("缺少分页或行数上限（LIMIT）"),
                QStringLiteral("未限制返回行数在结果集较大时会导致长耗时拉取与客户端内存膨胀，建议在交互查询中加入边界限制。"),
                quesail::trText(QStringLiteral("%1 -- 建议追加 %2"))
                    .arg(sql.trimmed(), limitClauseForDialect(dialect, 200))
            });
        }
    }

    if (suggestions.isEmpty() && elapsedMs >= 1000) {
        suggestions.append(SlowSqlSuggestion{
            QStringLiteral("info"),
            quesail::trText(QStringLiteral("查询耗时较长（%1 ms），建议更新表统计信息并核对执行计划")).arg(elapsedMs),
            QStringLiteral("未命中常见语法反模式，慢查询可能源于统计信息过期、锁等待或数据倾斜。"),
            usesPostgresCompatibleSql(dialect)
                ? QStringLiteral("ANALYZE %1;").arg(table)
                : QStringLiteral("ANALYZE TABLE %1;").arg(table)
        });
    }

    std::stable_sort(suggestions.begin(), suggestions.end(),
                     [](const SlowSqlSuggestion &a, const SlowSqlSuggestion &b) {
                         return severityRank(a.severity) < severityRank(b.severity);
                     });

    return suggestions;
}

ChartSpec inferChartSpecFromPrompt(const QString &prompt,
                                   const QStringList &columns,
                                   const QVector<QVector<QVariant>> &sampleRows) {
    ChartSpec spec;
    const QString promptTrimmed = prompt.trimmed();
    const QString promptLower = promptTrimmed.toLower();

    // 1. Infer chart kind
    if (containsAnyKeyword(promptLower, {QStringLiteral("折线"), QStringLiteral("趋势"), QStringLiteral("走势"),
                                         QStringLiteral("变化"), QStringLiteral("曲线"), QStringLiteral("line"),
                                         QStringLiteral("trend"), QStringLiteral("over time"), QStringLiteral("timeseries")})) {
        spec.kind = ChartKind::Line;
    } else if (containsAnyKeyword(promptLower, {QStringLiteral("饼"), QStringLiteral("占比"), QStringLiteral("比例"),
                                                QStringLiteral("份额"), QStringLiteral("构成"), QStringLiteral("pie"),
                                                QStringLiteral("donut"), QStringLiteral("share"), QStringLiteral("proportion"),
                                                QStringLiteral("ratio"), QStringLiteral("percentage")})) {
        spec.kind = ChartKind::Pie;
    } else if (containsAnyKeyword(promptLower, {QStringLiteral("面积"), QStringLiteral("area")})) {
        spec.kind = ChartKind::Area;
    } else if (containsAnyKeyword(promptLower, {QStringLiteral("散点"), QStringLiteral("相关性"),
                                                QStringLiteral("scatter"), QStringLiteral("correlation")})) {
        spec.kind = ChartKind::Scatter;
    } else {
        spec.kind = ChartKind::Bar;
    }

    // 2. Infer aggregation
    if (spec.kind == ChartKind::Scatter ||
        containsAnyKeyword(promptLower, {QStringLiteral("明细"), QStringLiteral("原始"), QStringLiteral("raw")})) {
        spec.aggregation = ChartAggregation::Raw;
    } else if (containsAnyKeyword(promptLower, {QStringLiteral("平均"), QStringLiteral("均值"),
                                                QStringLiteral("avg"), QStringLiteral("average"), QStringLiteral("mean")})) {
        spec.aggregation = ChartAggregation::Avg;
    } else if (containsAnyKeyword(promptLower, {QStringLiteral("最大"), QStringLiteral("最高"),
                                                QStringLiteral("max"), QStringLiteral("maximum"), QStringLiteral("peak")})) {
        spec.aggregation = ChartAggregation::Max;
    } else if (containsAnyKeyword(promptLower, {QStringLiteral("最小"), QStringLiteral("最低"),
                                                QStringLiteral("min"), QStringLiteral("minimum")})) {
        spec.aggregation = ChartAggregation::Min;
    } else if (containsAnyKeyword(promptLower, {QStringLiteral("次数"), QStringLiteral("个数"), QStringLiteral("计数"),
                                                QStringLiteral("多少条"), QStringLiteral("count")})) {
        spec.aggregation = ChartAggregation::Count;
    } else {
        spec.aggregation = ChartAggregation::Sum;
    }

    const int colCount = columns.size();
    if (colCount == 0) {
        spec.xColumn = 0;
        spec.yColumn = 0;
        spec.title = promptTrimmed.left(kMaxPromptTitleChars);
        return spec;
    }
    if (colCount == 1) {
        spec.xColumn = 0;
        spec.yColumn = 0;
        spec.title = promptTrimmed.isEmpty() ? columns.at(0) : promptTrimmed.left(kMaxPromptTitleChars);
        return spec;
    }

    // 3. Classify columns using sampleRows + column names
    struct ColProfile {
        bool isNumeric = false;
        bool isTemporal = false;
        bool isId = false;
        bool isMetricName = false;
        bool mentionedInPrompt = false;
    };

    QVector<ColProfile> profiles(colCount);
    const qsizetype sampleLimit = qMin<qsizetype>(sampleRows.size(), 100);

    for (int c = 0; c < colCount; ++c) {
        ColProfile &p = profiles[c];
        const QString colLower = columns.at(c).trimmed().toLower();
        p.isId = nameLooksId(colLower);
        p.isMetricName = nameLooksMetric(colLower);
        p.mentionedInPrompt = !colLower.isEmpty() && promptLower.contains(colLower);
        if (nameLooksTemporal(colLower))
            p.isTemporal = true;

        int nonNull = 0;
        int numHits = 0;
        int tempHits = 0;
        for (qsizetype r = 0; r < sampleLimit; ++r) {
            const QVector<QVariant> &row = sampleRows.at(r);
            if (c >= row.size())
                continue;
            const QVariant &val = row.at(c);
            if (!val.isValid() || val.isNull())
                continue;
            ++nonNull;
            if (isTemporalVariant(val))
                ++tempHits;
            else if (isNumericVariant(val))
                ++numHits;
        }
        if (nonNull > 0) {
            if (tempHits * 2 >= nonNull)
                p.isTemporal = true;
            else if (numHits * 2 >= nonNull && !p.isTemporal)
                p.isNumeric = true;
        } else if (p.isMetricName && !p.isTemporal) {
            p.isNumeric = true;
        }
    }

    // 4. Score X and Y column candidates
    int bestX = 0;
    double bestXScore = -1e9;
    for (int c = 0; c < colCount; ++c) {
        const ColProfile &p = profiles.at(c);
        double s = 0.0;
        if (spec.kind == ChartKind::Scatter) {
            if (p.isNumeric) s += 10.0;
            if (p.isId) s -= 4.0;
        } else if (spec.kind == ChartKind::Line || spec.kind == ChartKind::Area) {
            if (p.isTemporal) s += 15.0;
            if (!p.isNumeric) s += 5.0;
            if (p.isNumeric) s -= 6.0;
        } else {
            if (!p.isNumeric) s += 10.0;
            if (p.isTemporal) s -= 1.0;
            if (p.isId) s -= 3.0;
            if (p.isNumeric) s -= 6.0;
        }
        if (p.mentionedInPrompt)
            s += 5.0;
        if (s > bestXScore) {
            bestXScore = s;
            bestX = c;
        }
    }

    int bestY = (bestX == 0) ? 1 : 0;
    double bestYScore = -1e9;
    for (int c = 0; c < colCount; ++c) {
        if (c == bestX)
            continue;
        const ColProfile &p = profiles.at(c);
        double s = 0.0;
        if (p.isNumeric) s += 15.0;
        if (p.isMetricName) s += 6.0;
        if (p.isId) s -= 8.0;
        if (p.isTemporal) s -= 10.0;
        if (p.mentionedInPrompt) s += 4.0;
        if (s > bestYScore) {
            bestYScore = s;
            bestY = c;
        }
    }

    spec.xColumn = bestX;
    spec.yColumn = bestY;
    spec.title = promptTrimmed.isEmpty()
        ? QStringLiteral("%1 / %2").arg(columns.at(bestY), columns.at(bestX))
        : promptTrimmed.left(kMaxPromptTitleChars);
    return spec;
}

} // namespace quesail
