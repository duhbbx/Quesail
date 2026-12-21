#include "migration_engine_internal.hpp"
#include "quesail/query_context.hpp"

namespace quesail {
namespace migration_detail {
namespace {

bool supportsSessionSchemaSwitch(DatabaseKind k) {
    return k == K::Dameng || isOracleFamily(k) || isPostgresFamily(k) || k == K::Db2 ||
           k == K::SunDb || k == K::Oscar || k == K::XuguDb || k == K::Derby ||
           k == K::H2 || k == K::H2Legacy || k == K::HsqlDb ||
           k == K::Snowflake || k == K::DatabricksSql || isTrinoFamily(k) ||
           k == K::Exasol || k == K::Vertica;
}

QString foldUnquotedBySourceDialect(const QString &ident, DatabaseKind sourceKind) {
    if (isOracleFamily(sourceKind) || sourceKind == K::Dameng || sourceKind == K::Db2 ||
        sourceKind == K::Firebird || sourceKind == K::H2 || sourceKind == K::H2Legacy ||
        sourceKind == K::Derby || sourceKind == K::Snowflake) {
        return ident.toUpper();
    }
    if (isPostgresFamily(sourceKind))
        return ident.toLower();
    return ident;
}

QString unquoteIdentToken(const QString &raw) {
    int endPos = 0;
    SqlIdentToken tok;
    return parseSqlIdentAt(raw.trimmed(), 0, endPos, tok) ? tok.unquoted : raw.trimmed();
}

std::optional<QString> resolveKnownTarget(const QString &rawIdent,
                                          bool wasQuoted,
                                          DatabaseKind sourceKind,
                                          const QHash<QString, QString> &exactMap,
                                          const QHash<QString, QString> &foldedMap) {
    if (wasQuoted) {
        if (const auto it = exactMap.constFind(rawIdent); it != exactMap.cend())
            return it.value();
        if (const auto it = foldedMap.constFind(rawIdent.toCaseFolded()); it != foldedMap.cend())
            return it.value();
        return std::nullopt;
    }
    const QString dialectFolded = foldUnquotedBySourceDialect(rawIdent, sourceKind);
    if (const auto it = exactMap.constFind(dialectFolded); it != exactMap.cend())
        return it.value();
    if (const auto it = exactMap.constFind(rawIdent); it != exactMap.cend())
        return it.value();
    if (const auto it = foldedMap.constFind(rawIdent.toCaseFolded()); it != foldedMap.cend())
        return it.value();
    return std::nullopt;
}

bool didSchemaChange(const QString &effTargetSchema,
                     const QStringList &sourceQualifiers,
                     bool caseSensitiveMatching) {
    if (effTargetSchema.trimmed().isEmpty())
        return false;
    if (sourceQualifiers.size() > 1)
        return true;
    const Qt::CaseSensitivity cs = caseSensitiveMatching ? Qt::CaseSensitive : Qt::CaseInsensitive;
    for (const QString &q : sourceQualifiers) {
        const QString t = q.trimmed();
        if (!t.isEmpty() && t.compare(effTargetSchema.trimmed(), cs) != 0)
            return true;
    }
    return false;
}

} // namespace

ScopedTargetConnection openScopedTargetDatabase(const ConnectionProfile &target,
                                                const QString &targetSchema,
                                                const Cancellation &cancel) {
    ScopedTargetConnection out;
    const ConnectionProfile scopedDst = scopedProfileForSchema(target, targetSchema);
    out.db = connectDatabase(scopedDst);
    const QString eff = effectiveSchemaName(scopedDst, targetSchema);
    if (!eff.trimmed().isEmpty() && supportsSessionSchemaSwitch(scopedDst.driver)) {
        try {
            applyQuerySchema(*out.db, scopedDst, eff, cancel);
        } catch (const std::exception &e) {
            if (cancel && cancel->load())
                throw;
            out.schemaSwitchWarning =
                quesail::trText(QStringLiteral("目标会话切换 Schema %1 失败：%2"))
                    .arg(eff, QString::fromUtf8(e.what()));
        }
    }
    return out;
}

QString buildExportSessionContextSql(DatabaseKind targetDriver,
                                     const QString &targetSchema,
                                     const QString &targetDatabase) {
    return formatSessionSchemaSwitchSql(targetDriver, targetSchema, targetDatabase);
}

bool planHasCaseCollidingObjects(const MigrationTaskPlan &plan) {
    QHash<QString, QString> seenByFolded;
    for (const auto &obj : plan.objects) {
        const QString key = migrationObjectKindKey(obj.kind) + QLatin1Char(':') +
                            obj.schema.toCaseFolded() + QLatin1Char(':') +
                            obj.name.toCaseFolded();
        const auto it = seenByFolded.constFind(key);
        if (it != seenByFolded.cend() && it.value() != obj.name &&
            it.value().compare(obj.name, Qt::CaseInsensitive) == 0) {
            return true;
        }
        if (it == seenByFolded.cend())
            seenByFolded.insert(key, obj.name);
    }
    return false;
}

QString rewriteNonTableBodyKnownReferences(const QString &ddl,
                                           MigrationObjectKind kind,
                                           const QString &effTargetSchema,
                                           const QStringList &sourceQualifiers,
                                           DatabaseKind sourceKind,
                                           DatabaseKind targetKind,
                                           bool caseSensitiveMatching,
                                           const KnownMigratedObjects &known) {
    if (ddl.trimmed().isEmpty() ||
        (known.exactRelations.isEmpty() && known.foldedRelations.isEmpty() &&
         known.exactSequences.isEmpty() && known.foldedSequences.isEmpty())) {
        return ddl;
    }

    const QString trimmedTarget = effTargetSchema.trimmed();
    const bool qualifyWithTarget = !trimmedTarget.isEmpty() && !isSqliteFamily(targetKind);
    const bool schemaChanged = qualifyWithTarget && didSchemaChange(trimmedTarget, sourceQualifiers, caseSensitiveMatching);

    const QByteArray bytes = ddl.toUtf8();
    const auto lexed = sql::lex({bytes.constData(), size_t(bytes.size())}, scriptDialect(targetKind));
    if (lexed.tokens.empty())
        return ddl;

    QVector<size_t> code;
    code.reserve(static_cast<int>(lexed.tokens.size()));
    for (size_t i = 0; i < lexed.tokens.size(); ++i) {
        if (lexed.tokens[i].kind != sql::TokenKind::Comment)
            code.push_back(i);
    }
    if (code.isEmpty())
        return ddl;

    auto sliceOf = [&](size_t idx) -> QString {
        const auto &t = lexed.tokens[idx];
        return QString::fromUtf8(bytes.constData() + t.begin, static_cast<int>(t.end - t.begin));
    };
    auto isIdentOrWord = [&](size_t idx) -> bool {
        const auto k = lexed.tokens[idx].kind;
        return k == sql::TokenKind::Word || k == sql::TokenKind::Identifier;
    };
    auto isSym = [&](size_t idx, QLatin1Char ch) -> bool {
        return lexed.tokens[idx].kind == sql::TokenKind::Symbol && sliceOf(idx) == QString(ch);
    };
    auto isWordUpper = [&](size_t idx, QLatin1String kw) -> bool {
        return lexed.tokens[idx].kind == sql::TokenKind::Word &&
               sliceOf(idx).compare(kw, Qt::CaseInsensitive) == 0;
    };

    const int n = code.size();

    // Pass 1: Collect CTE names declared via WITH [RECURSIVE] <cte> [(...)] AS (...)
    QSet<QString> cteFoldedNames;
    for (int ci = 0; ci < n; ++ci) {
        if (!isWordUpper(code[ci], QLatin1String("WITH")))
            continue;
        int cursor = ci + 1;
        if (cursor < n && isWordUpper(code[cursor], QLatin1String("RECURSIVE")))
            ++cursor;
        while (cursor < n) {
            if (!isIdentOrWord(code[cursor]))
                break;
            const QString cteName = unquoteIdentToken(sliceOf(code[cursor]));
            ++cursor;
            if (cursor < n && isSym(code[cursor], QLatin1Char('('))) {
                int depth = 1;
                ++cursor;
                while (cursor < n && depth > 0) {
                    if (isSym(code[cursor], QLatin1Char('(')))
                        ++depth;
                    else if (isSym(code[cursor], QLatin1Char(')')))
                        --depth;
                    ++cursor;
                }
            }
            if (cursor >= n || !isWordUpper(code[cursor], QLatin1String("AS")))
                break;
            ++cursor;
            if (cursor >= n || !isSym(code[cursor], QLatin1Char('(')))
                break;
            if (!cteName.isEmpty())
                cteFoldedNames.insert(cteName.toCaseFolded());
            int depth = 1;
            ++cursor;
            while (cursor < n && depth > 0) {
                if (isSym(code[cursor], QLatin1Char('(')))
                    ++depth;
                else if (isSym(code[cursor], QLatin1Char(')')))
                    --depth;
                ++cursor;
            }
            if (cursor < n && isSym(code[cursor], QLatin1Char(','))) {
                ++cursor;
                continue;
            }
            break;
        }
    }

    // Track trigger header boundary so `ON <table>` only matches in the trigger header.
    int triggerBodyStart = n;
    if (kind == MigrationObjectKind::Trigger) {
        for (int ci = 0; ci < n; ++ci) {
            if (isWordUpper(code[ci], QLatin1String("BEGIN")) ||
                isWordUpper(code[ci], QLatin1String("DECLARE")) ||
                isWordUpper(code[ci], QLatin1String("FOR")) ||
                isWordUpper(code[ci], QLatin1String("WHEN")) ||
                isWordUpper(code[ci], QLatin1String("AS"))) {
                triggerBodyStart = ci;
                break;
            }
        }
    }

    struct Span {
        qsizetype begin = 0;
        qsizetype end = 0;
        QString replacement;
    };
    QVector<Span> spans;

    const QString schemaPrefix = qualifyWithTarget ? (quoteIdentifier(trimmedTarget, targetKind) + QLatin1Char('.')) : QString{};

    for (int ci = 0; ci < n; ++ci) {
        const size_t tIdx = code[ci];
        if (!isIdentOrWord(tIdx))
            continue;
        if (ci > 0 && (isSym(code[ci - 1], QLatin1Char('.')) ||
                       isSym(code[ci - 1], QLatin1Char(':')) ||
                       isSym(code[ci - 1], QLatin1Char('@')))) {
            continue;
        }

        const QString rawSlice = sliceOf(tIdx);
        const bool wasQuoted = (lexed.tokens[tIdx].kind == sql::TokenKind::Identifier);
        const QString rawIdent = unquoteIdentToken(rawSlice);

        // Case B: Unqualified sequence <seq>.NEXTVAL / <seq>.CURRVAL
        if (ci + 2 < n && isSym(code[ci + 1], QLatin1Char('.')) && isIdentOrWord(code[ci + 2])) {
            const QString memberUpper = unquoteIdentToken(sliceOf(code[ci + 2])).toUpper();
            if (memberUpper == QLatin1String("NEXTVAL") || memberUpper == QLatin1String("CURRVAL")) {
                if (const auto tgtSeq = resolveKnownTarget(rawIdent, wasQuoted, sourceKind,
                                                           known.exactSequences, known.foldedSequences)) {
                    const bool renamed = (tgtSeq->compare(rawIdent, Qt::CaseSensitive) != 0);
                    if (schemaChanged || renamed) {
                        const QString rep = (schemaChanged ? schemaPrefix : QString{}) +
                                            quoteIdentifier(*tgtSeq, targetKind);
                        if (rep != rawSlice) {
                            spans.push_back({static_cast<qsizetype>(lexed.tokens[tIdx].begin),
                                             static_cast<qsizetype>(lexed.tokens[tIdx].end),
                                             rep});
                        }
                    }
                }
            }
            continue;
        }

        // Skip qualified chains and function calls
        if (ci + 1 < n && (isSym(code[ci + 1], QLatin1Char('.')) || isSym(code[ci + 1], QLatin1Char('('))))
            continue;

        // Case A: Relation after object-introducing keyword
        if (ci == 0 || lexed.tokens[code[ci - 1]].kind != sql::TokenKind::Word)
            continue;
        const QString prevUpper = sliceOf(code[ci - 1]).toUpper();
        const bool isRelKeyword =
            prevUpper == QLatin1String("FROM") || prevUpper == QLatin1String("JOIN") ||
            prevUpper == QLatin1String("INTO") || prevUpper == QLatin1String("UPDATE") ||
            prevUpper == QLatin1String("REFERENCES") || prevUpper == QLatin1String("TRUNCATE") ||
            (kind == MigrationObjectKind::Trigger && ci < triggerBodyStart && prevUpper == QLatin1String("ON"));
        if (!isRelKeyword)
            continue;
        if (!wasQuoted && cteFoldedNames.contains(rawIdent.toCaseFolded()))
            continue;

        if (const auto tgtObj = resolveKnownTarget(rawIdent, wasQuoted, sourceKind,
                                                   known.exactRelations, known.foldedRelations)) {
            const bool renamed = (tgtObj->compare(rawIdent, Qt::CaseSensitive) != 0);
            if (schemaChanged || renamed) {
                const QString rep = (schemaChanged ? schemaPrefix : QString{}) +
                                    quoteIdentifier(*tgtObj, targetKind);
                if (rep != rawSlice) {
                    spans.push_back({static_cast<qsizetype>(lexed.tokens[tIdx].begin),
                                     static_cast<qsizetype>(lexed.tokens[tIdx].end),
                                     rep});
                }
            }
        }
    }

    if (spans.isEmpty())
        return ddl;

    QByteArray out;
    out.reserve(bytes.size() + spans.size() * 16);
    qsizetype cursor = 0;
    for (const auto &s : spans) {
        if (s.begin < cursor || s.end > bytes.size())
            continue;
        out.append(bytes.constData() + cursor, s.begin - cursor);
        out.append(s.replacement.toUtf8());
        cursor = s.end;
    }
    out.append(bytes.constData() + cursor, bytes.size() - cursor);
    return QString::fromUtf8(out);
}

} // namespace migration_detail
} // namespace quesail
