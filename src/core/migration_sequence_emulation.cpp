// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "migration_sequence_emulation.hpp"

#include "migration_dialect_caps.hpp"
#include "migration_engine_internal.hpp"
#include "migration_procedural_lower.hpp"
#include "quesail/catalog.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/i18n.hpp"
#include "quesail/sql.hpp"

#include <QByteArray>
#include <QVector>

#include <algorithm>
#include <limits>
#include <string>
#include <vector>

namespace quesail {
namespace migration_seq {
namespace {

QString stripIdentQuotes(const QString &raw) {
    QString s = raw.trimmed();
    if (s.size() >= 2) {
        const QChar first = s.front();
        const QChar last = s.back();
        if (first == QLatin1Char('"') && last == QLatin1Char('"')) {
            s = s.mid(1, s.size() - 2);
            s.replace(QStringLiteral("\"\""), QStringLiteral("\""));
            return s;
        }
        if (first == QLatin1Char('`') && last == QLatin1Char('`')) {
            s = s.mid(1, s.size() - 2);
            s.replace(QStringLiteral("``"), QStringLiteral("`"));
            return s;
        }
        if (first == QLatin1Char('[') && last == QLatin1Char(']')) {
            s = s.mid(1, s.size() - 2);
            s.replace(QStringLiteral("]]"), QStringLiteral("]"));
            return s;
        }
    }
    return s;
}

QString stripSqlStringQuotes(const QString &raw) {
    QString s = raw.trimmed();
    if (s.size() >= 2 && s.front() == QLatin1Char('\'') && s.back() == QLatin1Char('\'')) {
        s = s.mid(1, s.size() - 2);
        s.replace(QStringLiteral("''"), QStringLiteral("'"));
    }
    return s;
}

QString escapeSqlStringLiteral(QString value) {
    value.replace(QLatin1Char('\''), QStringLiteral("''"));
    return value;
}

void addUniqueNote(QStringList &notes, const QString &note) {
    const QString trimmed = note.trimmed();
    if (!trimmed.isEmpty() && !notes.contains(trimmed))
        notes.append(trimmed);
}

void escalateStatus(DdlConversionStatus &status, DdlConversionStatus next) {
    if (static_cast<int>(next) > static_cast<int>(status))
        status = next;
}

bool parseClampedInt64(const std::optional<QString> &rawOpt, qint64 fallback, bool &clamped, qint64 &out) {
    if (!rawOpt.has_value()) {
        out = fallback;
        return false;
    }
    QString s = rawOpt->trimmed();
    if (s.isEmpty()) {
        out = fallback;
        return false;
    }
    bool ok = false;
    const qlonglong val = s.toLongLong(&ok);
    if (ok) {
        out = static_cast<qint64>(val);
        return true;
    }
    // Check for overflow (e.g. Oracle 9999999999999999999999999999 or -9999999999999999999999999999).
    const bool neg = s.startsWith(QLatin1Char('-'));
    const QString digits = (neg || s.startsWith(QLatin1Char('+'))) ? s.mid(1) : s;
    const bool allDigits = !digits.isEmpty() && std::all_of(digits.cbegin(), digits.cend(), [](QChar c) {
        return c.isDigit();
    });
    if (allDigits) {
        out = neg ? (std::numeric_limits<qint64>::min() + 1) : std::numeric_limits<qint64>::max();
        clamped = true;
        return true;
    }
    out = fallback;
    return false;
}

QString qualifyHelper(const QString &schema, const char *name, DatabaseKind targetKind) {
    const QString qName = quoteIdentifier(QString::fromLatin1(name), targetKind);
    if (!schema.trimmed().isEmpty())
        return quoteIdentifier(schema.trimmed(), targetKind) + QLatin1Char('.') + qName;
    return qName;
}

QString extractLastQualifiedPart(const QString &raw) {
    QString work = raw.trimmed();
    if (work.isEmpty())
        return {};
    int lastDot = -1;
    QChar quote;
    for (int i = 0; i < work.size(); ++i) {
        const QChar c = work.at(i);
        if (!quote.isNull()) {
            if (c == quote) {
                if (i + 1 < work.size() && work.at(i + 1) == quote) {
                    ++i;
                    continue;
                }
                quote = QChar();
            } else if (quote == QLatin1Char('[') && c == QLatin1Char(']')) {
                quote = QChar();
            }
            continue;
        }
        if (c == QLatin1Char('"') || c == QLatin1Char('`') || c == QLatin1Char('[')) {
            quote = c;
            continue;
        }
        if (c == QLatin1Char('.'))
            lastDot = i;
    }
    return stripIdentQuotes(lastDot >= 0 ? work.mid(lastDot + 1) : work);
}

struct TokView {
    QByteArray bytes;
    std::vector<sql::Token> sig;

    TokView(const QString &sql, DatabaseKind kind)
        : bytes(sql.toUtf8()) {
        const auto lexed = sql::lex({bytes.constData(), static_cast<size_t>(bytes.size())}, scriptDialect(kind));
        sig.reserve(lexed.tokens.size());
        for (const auto &tok : lexed.tokens) {
            if (tok.kind == sql::TokenKind::Comment)
                continue;
            sig.push_back(tok);
        }
    }

    size_t size() const { return sig.size(); }

    QString slice(size_t i) const {
        const auto &t = sig[i];
        return QString::fromUtf8(bytes.constData() + t.begin, static_cast<int>(t.end - t.begin));
    }

    QString upper(size_t i) const { return slice(i).toUpper(); }

    bool isWord(size_t i) const {
        if (i >= sig.size())
            return false;
        const auto k = sig[i].kind;
        return k == sql::TokenKind::Word || k == sql::TokenKind::Identifier;
    }

    bool isKeyword(size_t i, const char *kw) const {
        return i < sig.size() && sig[i].kind != sql::TokenKind::Identifier &&
               sig[i].kind != sql::TokenKind::String &&
               upper(i) == QLatin1String(kw);
    }

    bool isSymbol(size_t i, const char *sym) const {
        return i < sig.size() && sig[i].kind == sql::TokenKind::Symbol &&
               slice(i) == QLatin1String(sym);
    }
};

struct ByteEdit {
    size_t begin = 0;
    size_t end = 0;
    QByteArray replacement;
};

} // namespace

bool supportsEmulatedSequenceFunctions(DatabaseKind targetKind) {
    const auto caps = migration_caps::capabilitiesFor(targetKind);
    return !caps.supportsNativeSequences &&
           caps.usesSqlPsmProceduralFamily &&
           isMySqlFamily(targetKind) &&
           targetKind != DatabaseKind::TiDB;
}

QString resolveEmulatedSequenceKey(const QString &seqName,
                                   const migration_proc::ProceduralConversionContext *ctx) {
    const QString cleaned = stripIdentQuotes(seqName);
    if (cleaned.isEmpty() || !ctx)
        return cleaned;
    if (ctx->exactSequenceTargetNames.contains(cleaned))
        return ctx->exactSequenceTargetNames.value(cleaned);
    if (!ctx->caseSensitiveMatching) {
        const QString folded = cleaned.toCaseFolded();
        if (ctx->foldedSequenceTargetNames.contains(folded))
            return ctx->foldedSequenceTargetNames.value(folded);
    }
    return cleaned;
}

QString renderEmulatedSequenceDdl(const SequenceSpecIR &spec,
                                  DatabaseKind targetKind,
                                  const migration_proc::ProceduralConversionContext *ctx,
                                  QStringList &notes,
                                  DdlConversionStatus &status) {
    if (!spec.parsed || spec.name.trimmed().isEmpty())
        return {};

    const QString effSchema = (ctx && !ctx->targetSchema.trimmed().isEmpty())
                                  ? ctx->targetSchema.trimmed()
                                  : spec.schema.trimmed();
    const QString seqKey = resolveEmulatedSequenceKey(spec.name, ctx);
    const QString escapedKey = escapeSqlStringLiteral(seqKey);

    bool clamped = false;
    qint64 incVal = 1;
    parseClampedInt64(spec.incrementBy, 1, clamped, incVal);
    if (incVal == 0)
        incVal = 1;
    const qint64 defaultMin = (incVal > 0) ? 1 : (std::numeric_limits<qint64>::min() + 1);
    const qint64 defaultMax = (incVal > 0) ? std::numeric_limits<qint64>::max() : -1;
    qint64 minVal = defaultMin;
    qint64 maxVal = defaultMax;
    parseClampedInt64(spec.minValue, defaultMin, clamped, minVal);
    parseClampedInt64(spec.maxValue, defaultMax, clamped, maxVal);
    const qint64 defaultStart = (incVal > 0) ? minVal : maxVal;
    qint64 startVal = defaultStart;
    parseClampedInt64(spec.startWith, defaultStart, clamped, startVal);
    const int isCycle = spec.cycle ? 1 : 0;

    if (clamped) {
        addUniqueNote(notes, QStringLiteral("序列上下限超出 64 位整数范围，已在序列表模拟中钳制为 BIGINT 极值"));
    }

    const QString qTable = qualifyHelper(effSchema, kSequenceTableName, targetKind);

    if (supportsEmulatedSequenceFunctions(targetKind)) {
        const QString qNextVal = qualifyHelper(effSchema, kNextValFuncName, targetKind);
        const QString qCurrVal = qualifyHelper(effSchema, kCurrValFuncName, targetKind);
        const QString ddl = QStringLiteral(
            "CREATE TABLE IF NOT EXISTS %1 (\n"
            "  `seq_name` VARCHAR(128) NOT NULL PRIMARY KEY,\n"
            "  `current_value` BIGINT NOT NULL,\n"
            "  `increment_by` BIGINT NOT NULL DEFAULT 1,\n"
            "  `min_value` BIGINT NOT NULL DEFAULT 1,\n"
            "  `max_value` BIGINT NOT NULL DEFAULT 9223372036854775807,\n"
            "  `is_cycle` TINYINT(1) NOT NULL DEFAULT 0,\n"
            "  `is_called` TINYINT(1) NOT NULL DEFAULT 0\n"
            ");\n\n"
            "INSERT IGNORE INTO %1 (`seq_name`, `current_value`, `increment_by`, `min_value`, `max_value`, `is_cycle`, `is_called`)\n"
            "VALUES ('%2', %3, %4, %5, %6, %7, 0);\n\n"
            "DROP FUNCTION IF EXISTS %8;\n\n"
            "CREATE FUNCTION %8(p_seq_name VARCHAR(128))\n"
            "RETURNS BIGINT\n"
            "NOT DETERMINISTIC\n"
            "MODIFIES SQL DATA\n"
            "BEGIN\n"
            "  DECLARE v_curr BIGINT;\n"
            "  DECLARE v_inc BIGINT;\n"
            "  DECLARE v_min BIGINT;\n"
            "  DECLARE v_max BIGINT;\n"
            "  DECLARE v_cycle TINYINT(1);\n"
            "  DECLARE v_called TINYINT(1);\n"
            "  DECLARE v_next BIGINT;\n"
            "  SELECT `current_value`, `increment_by`, `min_value`, `max_value`, `is_cycle`, `is_called`\n"
            "    INTO v_curr, v_inc, v_min, v_max, v_cycle, v_called\n"
            "    FROM %1\n"
            "    WHERE `seq_name` = p_seq_name\n"
            "    FOR UPDATE;\n"
            "  IF v_curr IS NULL THEN\n"
            "    SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT = 'Sequence not found in _quesail_sequences';\n"
            "  END IF;\n"
            "  IF v_called = 0 THEN\n"
            "    SET v_next = v_curr;\n"
            "  ELSE\n"
            "    SET v_next = v_curr + v_inc;\n"
            "    IF v_inc > 0 AND v_next > v_max THEN\n"
            "      IF v_cycle = 1 THEN\n"
            "        SET v_next = v_min;\n"
            "      ELSE\n"
            "        SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT = 'Sequence exceeded MAXVALUE';\n"
            "      END IF;\n"
            "    ELSEIF v_inc < 0 AND v_next < v_min THEN\n"
            "      IF v_cycle = 1 THEN\n"
            "        SET v_next = v_max;\n"
            "      ELSE\n"
            "        SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT = 'Sequence fell below MINVALUE';\n"
            "      END IF;\n"
            "    END IF;\n"
            "  END IF;\n"
            "  UPDATE %1\n"
            "    SET `current_value` = v_next, `is_called` = 1\n"
            "    WHERE `seq_name` = p_seq_name;\n"
            "  RETURN v_next;\n"
            "END;\n\n"
            "DROP FUNCTION IF EXISTS %9;\n\n"
            "CREATE FUNCTION %9(p_seq_name VARCHAR(128))\n"
            "RETURNS BIGINT\n"
            "NOT DETERMINISTIC\n"
            "READS SQL DATA\n"
            "BEGIN\n"
            "  DECLARE v_curr BIGINT;\n"
            "  DECLARE v_called TINYINT(1);\n"
            "  SELECT `current_value`, `is_called`\n"
            "    INTO v_curr, v_called\n"
            "    FROM %1\n"
            "    WHERE `seq_name` = p_seq_name;\n"
            "  IF v_curr IS NULL OR v_called = 0 THEN\n"
            "    SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT = 'Sequence currval is not yet defined';\n"
            "  END IF;\n"
            "  RETURN v_curr;\n"
            "END;")
            .arg(qTable, escapedKey)
            .arg(startVal)
            .arg(incVal)
            .arg(minVal)
            .arg(maxVal)
            .arg(isCycle)
            .arg(qNextVal, qCurrVal);

        addUniqueNote(notes, QStringLiteral("已启用序列表模拟策略：生成 _quesail_sequences 表及 _quesail_nextval/_quesail_currval 函数（若目标开启 binlog 请确保 log_bin_trust_function_creators = 1 或具备对应权限）"));
        escalateStatus(status, DdlConversionStatus::Warning);
        return ddl;
    }

    // Targets without stored function support (e.g. SQLite, TiDB): table + seed row only.
    const bool sqliteLike = migration_detail::isSqliteFamily(targetKind);
    const QString ddl = sqliteLike
        ? QStringLiteral(
              "CREATE TABLE IF NOT EXISTS %1 (\n"
              "  \"seq_name\" TEXT NOT NULL PRIMARY KEY,\n"
              "  \"current_value\" INTEGER NOT NULL,\n"
              "  \"increment_by\" INTEGER NOT NULL DEFAULT 1,\n"
              "  \"min_value\" INTEGER NOT NULL DEFAULT 1,\n"
              "  \"max_value\" INTEGER NOT NULL DEFAULT 9223372036854775807,\n"
              "  \"is_cycle\" INTEGER NOT NULL DEFAULT 0,\n"
              "  \"is_called\" INTEGER NOT NULL DEFAULT 0\n"
              ");\n\n"
              "INSERT OR IGNORE INTO %1 (\"seq_name\", \"current_value\", \"increment_by\", \"min_value\", \"max_value\", \"is_cycle\", \"is_called\")\n"
              "VALUES ('%2', %3, %4, %5, %6, %7, 0);")
              .arg(qTable, escapedKey)
              .arg(startVal)
              .arg(incVal)
              .arg(minVal)
              .arg(maxVal)
              .arg(isCycle)
        : QStringLiteral(
              "CREATE TABLE IF NOT EXISTS %1 (\n"
              "  `seq_name` VARCHAR(128) NOT NULL PRIMARY KEY,\n"
              "  `current_value` BIGINT NOT NULL,\n"
              "  `increment_by` BIGINT NOT NULL DEFAULT 1,\n"
              "  `min_value` BIGINT NOT NULL DEFAULT 1,\n"
              "  `max_value` BIGINT NOT NULL DEFAULT 9223372036854775807,\n"
              "  `is_cycle` TINYINT(1) NOT NULL DEFAULT 0,\n"
              "  `is_called` TINYINT(1) NOT NULL DEFAULT 0\n"
              ");\n\n"
              "INSERT IGNORE INTO %1 (`seq_name`, `current_value`, `increment_by`, `min_value`, `max_value`, `is_cycle`, `is_called`)\n"
              "VALUES ('%2', %3, %4, %5, %6, %7, 0);")
              .arg(qTable, escapedKey)
              .arg(startVal)
              .arg(incVal)
              .arg(minVal)
              .arg(maxVal)
              .arg(isCycle);

    addUniqueNote(notes, QStringLiteral("目标库不支持存储函数，已仅生成 _quesail_sequences 序列表与初始种子行，请在应用层通过原子 UPDATE 递增序列"));
    escalateStatus(status, DdlConversionStatus::Warning);
    return ddl;
}

QString rewriteSequenceCallsInProceduralBody(const QString &body,
                                             DatabaseKind sourceKind,
                                             DatabaseKind targetKind,
                                             const migration_proc::ProceduralConversionContext *ctx,
                                             int &rewrittenCount) {
    rewrittenCount = 0;
    if (body.trimmed().isEmpty())
        return body;

    const QString effSchema = (ctx && !ctx->targetSchema.trimmed().isEmpty())
                                  ? ctx->targetSchema.trimmed()
                                  : QString{};
    const QString qNextVal = qualifyHelper(effSchema, kNextValFuncName, targetKind);
    const QString qCurrVal = qualifyHelper(effSchema, kCurrValFuncName, targetKind);

    const TokView tv(body, sourceKind);
    std::vector<ByteEdit> edits;

    auto makeCall = [&](bool isCurrVal, const QString &rawSeq) {
        const QString key = escapeSqlStringLiteral(resolveEmulatedSequenceKey(rawSeq, ctx));
        return QStringLiteral("%1('%2')").arg(isCurrVal ? qCurrVal : qNextVal, key);
    };

    for (size_t i = 0; i < tv.size(); ++i) {
        // Form 2: NEXT VALUE FOR [schema.]seq
        if (i + 3 < tv.size() &&
            tv.isKeyword(i, "NEXT") &&
            tv.isKeyword(i + 1, "VALUE") &&
            tv.isKeyword(i + 2, "FOR") &&
            tv.isWord(i + 3)) {
            size_t endIdx = i + 3;
            QString seqPart = tv.slice(endIdx);
            if (endIdx + 2 < tv.size() && tv.isSymbol(endIdx + 1, ".") && tv.isWord(endIdx + 2)) {
                seqPart = tv.slice(endIdx + 2);
                endIdx += 2;
            }
            edits.push_back({tv.sig[i].begin, tv.sig[endIdx].end, makeCall(false, seqPart).toUtf8()});
            i = endIdx;
            continue;
        }

        // Form 3: nextval('[schema.]seq') / currval('[schema.]seq')
        if (i + 3 < tv.size() &&
            (tv.isKeyword(i, "NEXTVAL") || tv.isKeyword(i, "CURRVAL")) &&
            tv.isSymbol(i + 1, "(") &&
            tv.sig[i + 2].kind == sql::TokenKind::String &&
            tv.isSymbol(i + 3, ")")) {
            const bool isCurr = tv.isKeyword(i, "CURRVAL");
            const QString rawArg = stripSqlStringQuotes(tv.slice(i + 2));
            const QString seqPart = extractLastQualifiedPart(rawArg);
            if (!seqPart.isEmpty()) {
                edits.push_back({tv.sig[i].begin, tv.sig[i + 3].end, makeCall(isCurr, seqPart).toUtf8()});
                i += 3;
                continue;
            }
        }

        // Form 1: [schema.]seq.NEXTVAL / .CURRVAL
        if (i + 2 < tv.size() && tv.isWord(i) && tv.isSymbol(i + 1, ".")) {
            if (tv.isKeyword(i + 2, "NEXTVAL") || tv.isKeyword(i + 2, "CURRVAL")) {
                // Skip if preceded by '.' (already matched as schema.seq.NEXTVAL below)
                if (i == 0 || !tv.isSymbol(i - 1, ".")) {
                    const bool isCurr = tv.isKeyword(i + 2, "CURRVAL");
                    edits.push_back({tv.sig[i].begin, tv.sig[i + 2].end, makeCall(isCurr, tv.slice(i)).toUtf8()});
                    i += 2;
                    continue;
                }
            } else if (i + 4 < tv.size() && tv.isWord(i + 2) && tv.isSymbol(i + 3, ".") &&
                       (tv.isKeyword(i + 4, "NEXTVAL") || tv.isKeyword(i + 4, "CURRVAL"))) {
                const bool isCurr = tv.isKeyword(i + 4, "CURRVAL");
                edits.push_back({tv.sig[i].begin, tv.sig[i + 4].end, makeCall(isCurr, tv.slice(i + 2)).toUtf8()});
                i += 4;
                continue;
            }
        }
    }

    if (edits.empty())
        return body;

    rewrittenCount = static_cast<int>(edits.size());
    QByteArray out;
    out.reserve(tv.bytes.size() + rewrittenCount * 32);
    size_t cursor = 0;
    for (const auto &e : edits) {
        out.append(tv.bytes.constData() + cursor, static_cast<int>(e.begin - cursor));
        out.append(e.replacement);
        cursor = e.end;
    }
    out.append(tv.bytes.constData() + cursor, static_cast<int>(tv.bytes.size() - cursor));
    return QString::fromUtf8(out);
}

bool trySplitMixedMySqlScript(const QString &block,
                              DatabaseKind targetKind,
                              QStringList &outStmts) {
    if (!isMySqlFamily(targetKind) || block.trimmed().isEmpty())
        return false;

    const TokView tv(block, targetKind);
    bool hasCompoundHeader = false;
    for (size_t i = 0; i + 1 < tv.size(); ++i) {
        if (!tv.isKeyword(i, "CREATE"))
            continue;
        size_t k = i + 1;
        if (tv.isKeyword(k, "OR") && tv.isKeyword(k + 1, "REPLACE"))
            k += 2;
        if (tv.isKeyword(k, "DEFINER"))
            continue;
        if (tv.isKeyword(k, "FUNCTION") || tv.isKeyword(k, "PROCEDURE") || tv.isKeyword(k, "TRIGGER")) {
            hasCompoundHeader = true;
            break;
        }
    }
    if (!hasCompoundHeader)
        return false;

    QStringList parsed;
    size_t stmtStart = 0;
    bool inRoutineHeader = false;
    bool inCompoundBody = false;
    int depth = 0;
    bool afterEnd = false;

    auto flushStmt = [&](size_t endByte, bool keepSemicolon) {
        QString s = QString::fromUtf8(tv.bytes.constData() + stmtStart,
                                      static_cast<int>(endByte - stmtStart)).trimmed();
        if (!keepSemicolon && s.endsWith(QLatin1Char(';')))
            s.chop(1);
        s = s.trimmed();
        if (!s.isEmpty())
            parsed.append(std::move(s));
    };

    for (size_t i = 0; i < tv.size(); ++i) {
        if (!inRoutineHeader && !inCompoundBody) {
            if (tv.isKeyword(i, "CREATE")) {
                size_t k = i + 1;
                if (tv.isKeyword(k, "OR") && tv.isKeyword(k + 1, "REPLACE"))
                    k += 2;
                if (tv.isKeyword(k, "FUNCTION") || tv.isKeyword(k, "PROCEDURE") || tv.isKeyword(k, "TRIGGER")) {
                    inRoutineHeader = true;
                    stmtStart = tv.sig[i].begin;
                    afterEnd = false;
                    continue;
                }
            }
            if (tv.isSymbol(i, ";")) {
                flushStmt(tv.sig[i].end, false);
                stmtStart = tv.sig[i].end;
            }
            continue;
        }

        if (inRoutineHeader) {
            if (tv.isKeyword(i, "BEGIN")) {
                inRoutineHeader = false;
                inCompoundBody = true;
                depth = 1;
                afterEnd = false;
            } else if (tv.isSymbol(i, ";")) {
                // Single-statement routine without BEGIN..END block.
                flushStmt(tv.sig[i].end, false);
                stmtStart = tv.sig[i].end;
                inRoutineHeader = false;
            }
            continue;
        }

        // Inside compound BEGIN..END body:
        if (afterEnd) {
            if (tv.isKeyword(i, "IF") || tv.isKeyword(i, "CASE") || tv.isKeyword(i, "LOOP") ||
                tv.isKeyword(i, "WHILE") || tv.isKeyword(i, "REPEAT")) {
                afterEnd = false;
                continue;
            }
            afterEnd = false;
        }

        if (tv.isKeyword(i, "BEGIN") || tv.isKeyword(i, "IF") || tv.isKeyword(i, "CASE") ||
            tv.isKeyword(i, "LOOP") || tv.isKeyword(i, "WHILE") || tv.isKeyword(i, "REPEAT")) {
            ++depth;
        } else if (tv.isKeyword(i, "END")) {
            --depth;
            afterEnd = true;
            if (depth <= 0) {
                size_t endByte = tv.sig[i].end;
                if (i + 1 < tv.size() && tv.isSymbol(i + 1, ";")) {
                    endByte = tv.sig[i + 1].end;
                    ++i;
                }
                flushStmt(endByte, true);
                stmtStart = endByte;
                inCompoundBody = false;
                depth = 0;
                afterEnd = false;
            }
        }
    }

    if (stmtStart < static_cast<size_t>(tv.bytes.size())) {
        QString tail = QString::fromUtf8(tv.bytes.constData() + stmtStart,
                                         static_cast<int>(tv.bytes.size() - stmtStart)).trimmed();
        if (!tail.isEmpty() && !inCompoundBody)
            parsed.append(std::move(tail));
    }

    if (parsed.isEmpty())
        return false;
    outStmts.append(parsed);
    return true;
}

QString formatTableSequenceDefaultGuidance(DatabaseKind targetKind,
                                           const QString &targetSchema,
                                           const QString &tableName,
                                           const QString &columnName,
                                           const QString &resolvedSeqName,
                                           bool notNull) {
    const QString seqKey = escapeSqlStringLiteral(stripIdentQuotes(resolvedSeqName));
    if (supportsEmulatedSequenceFunctions(targetKind)) {
        const QString qNextVal = qualifyHelper(targetSchema, kNextValFuncName, targetKind);
        const QString qCol = quoteIdentifier(columnName, targetKind);
        if (notNull) {
            return quesail::trText(
                QStringLiteral("字段 %1.%2（NOT NULL）的序列默认值已在目标 CREATE TABLE 中省略（目标库不允许在 DEFAULT 中调用存储函数）；请按需添加 BEFORE INSERT 触发器执行 SET NEW.%3 = %4('%5')"))
                .arg(tableName, columnName, qCol, qNextVal, seqKey);
        }
        return quesail::trText(
            QStringLiteral("字段 %1.%2 的序列默认值已在目标 CREATE TABLE 中省略（目标库不允许在 DEFAULT 中调用存储函数）；请按需添加 BEFORE INSERT 触发器执行 SET NEW.%3 = %4('%5')"))
            .arg(tableName, columnName, qCol, qNextVal, seqKey);
    }
    return quesail::trText(
        QStringLiteral("字段 %1.%2 的序列默认值已在目标 CREATE TABLE 中省略；目标库不支持存储函数，请在写入前通过 _quesail_sequences 表为序列 '%3' 取号"))
        .arg(tableName, columnName, seqKey);
}

} // namespace migration_seq
} // namespace quesail
