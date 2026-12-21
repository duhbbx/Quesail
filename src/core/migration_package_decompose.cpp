// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "migration_package_decompose.hpp"

#include "migration_engine_internal.hpp"
#include "migration_procedural_lower.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/i18n.hpp"
#include "quesail/sql.hpp"

#include <QByteArray>
#include <QHash>
#include <QRegularExpression>
#include <QVector>

#include <algorithm>
#include <vector>

namespace quesail {
namespace migration_pkg {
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

QString stripIdentQuotes(const QString &raw) {
    QString s = raw.trimmed();
    if (s.size() >= 2 && s.front() == QLatin1Char('"') && s.back() == QLatin1Char('"')) {
        s = s.mid(1, s.size() - 2);
        s.replace(QStringLiteral("\"\""), QStringLiteral("\""));
    }
    return s;
}

struct TokView {
    QByteArray bytes;
    std::vector<sql::Token> sig;

    TokView(const QString &sql, DatabaseKind kind) : bytes(sql.toUtf8()) {
        const auto lexed = sql::lex({bytes.constData(), static_cast<size_t>(bytes.size())}, scriptDialect(kind));
        sig.reserve(lexed.tokens.size());
        for (const auto &tok : lexed.tokens) {
            if (tok.kind != sql::TokenKind::Comment)
                sig.push_back(tok);
        }
    }

    size_t size() const { return sig.size(); }

    QString raw(size_t i) const {
        if (i >= sig.size())
            return {};
        return QString::fromUtf8(bytes.constData() + sig[i].begin, static_cast<int>(sig[i].end - sig[i].begin));
    }

    QString upper(size_t i) const { return raw(i).toUpper(); }

    QString sliceBytes(size_t beginByte, size_t endByte) const {
        if (beginByte >= endByte || endByte > static_cast<size_t>(bytes.size()))
            return {};
        return QString::fromUtf8(bytes.constData() + beginByte, static_cast<int>(endByte - beginByte));
    }

    bool isWord(size_t i, const char *kw) const {
        return i < sig.size() && sig[i].kind == sql::TokenKind::Word && upper(i) == QLatin1String(kw);
    }

    bool isIdentLike(size_t i) const {
        return i < sig.size() && (sig[i].kind == sql::TokenKind::Word || sig[i].kind == sql::TokenKind::Identifier);
    }

    bool isSymbol(size_t i, const char *sym) const {
        return i < sig.size() && sig[i].kind == sql::TokenKind::Symbol && raw(i) == QLatin1String(sym);
    }

    size_t skipParen(size_t openIdx) const {
        if (openIdx >= sig.size() || !isSymbol(openIdx, "("))
            return sig.size();
        int depth = 1;
        for (size_t i = openIdx + 1; i < sig.size(); ++i) {
            if (isSymbol(i, "(")) ++depth;
            else if (isSymbol(i, ")")) {
                if (--depth == 0) return i;
            }
        }
        return sig.size();
    }
};

struct PackageMember {
    bool isFunction = false;
    QString name;
    QString headerSql;
    QString bodySql;
};

struct ByteEdit {
    size_t begin = 0;
    size_t end = 0;
    QByteArray replacement;
};

QString rewriteIntraPackageCalls(const QString &sql, DatabaseKind sourceKind,
                                 const QString &pkgName,
                                 const QHash<QString, QString> &memberMap) {
    if (memberMap.isEmpty() || sql.trimmed().isEmpty())
        return sql;
    const QString pkgFold = pkgName.toCaseFolded();
    const TokView tv(sql, sourceKind);
    std::vector<ByteEdit> edits;

    for (size_t i = 0; i < tv.size(); ++i) {
        // Qualified: <pkg>.<member>
        if (i + 2 < tv.size() && tv.isIdentLike(i) && tv.isSymbol(i + 1, ".") && tv.isIdentLike(i + 2)) {
            if (stripIdentQuotes(tv.raw(i)).toCaseFolded() == pkgFold) {
                const QString memFold = stripIdentQuotes(tv.raw(i + 2)).toCaseFolded();
                if (memberMap.contains(memFold)) {
                    edits.push_back({tv.sig[i].begin, tv.sig[i + 2].end, memberMap.value(memFold).toUtf8()});
                    i += 2;
                    continue;
                }
            }
        }
        // Unqualified sibling call: <member>(
        if (i + 1 < tv.size() && tv.isIdentLike(i) && tv.isSymbol(i + 1, "(") &&
            (i == 0 || !tv.isSymbol(i - 1, "."))) {
            const QString memFold = stripIdentQuotes(tv.raw(i)).toCaseFolded();
            if (memberMap.contains(memFold))
                edits.push_back({tv.sig[i].begin, tv.sig[i].end, memberMap.value(memFold).toUtf8()});
        }
    }

    if (edits.empty())
        return sql;
    std::sort(edits.begin(), edits.end(), [](const ByteEdit &a, const ByteEdit &b) {
        return a.begin < b.begin;
    });
    QByteArray out;
    size_t cursor = 0;
    for (const auto &e : edits) {
        if (e.begin < cursor || e.end > static_cast<size_t>(tv.bytes.size()))
            continue;
        out.append(tv.bytes.constData() + cursor, static_cast<int>(e.begin - cursor));
        out.append(e.replacement);
        cursor = e.end;
    }
    out.append(tv.bytes.constData() + cursor, static_cast<int>(tv.bytes.size() - cursor));
    return QString::fromUtf8(out);
}

void parsePackageStateVars(const QString &section, QStringList &stateVarsOut) {
    static const QRegularExpression varRx(
        QStringLiteral("(?im)^[ \\t]*([A-Za-z_][A-Za-z0-9_]*)\\s+(?:CONSTANT\\s+)?(?:NUMBER|VARCHAR2|NVARCHAR2|INT|INTEGER|DATE|TIMESTAMP|BOOLEAN|CLOB|BLOB|CHAR)\\b[^;]*;"));
    auto it = varRx.globalMatch(section);
    while (it.hasNext()) {
        const QString v = it.next().captured(1).trimmed();
        if (!v.isEmpty() && !stateVarsOut.contains(v, Qt::CaseInsensitive))
            stateVarsOut.append(v);
    }
}

void parsePackageBodyMembers(const QString &bodySection, DatabaseKind sourceKind,
                             QVector<PackageMember> &membersOut, QStringList &stateVarsOut) {
    const TokView tv(bodySection, sourceKind);
    size_t stateStart = 0;
    bool inFirstMember = false;

    for (size_t i = 0; i + 2 < tv.size(); ++i) {
        if (!tv.isWord(i, "PROCEDURE") && !tv.isWord(i, "FUNCTION"))
            continue;
        // Guard against END procedure_name; or forward tokens
        if (i > 0 && tv.isWord(i - 1, "END"))
            continue;
        if (!inFirstMember) {
            const QString preSection = tv.sliceBytes(stateStart, tv.sig[i].begin).trimmed();
            parsePackageStateVars(preSection, stateVarsOut);
            inFirstMember = true;
        }
        const bool isFunc = tv.isWord(i, "FUNCTION");
        if (!tv.isIdentLike(i + 1))
            continue;
        const QString memName = stripIdentQuotes(tv.raw(i + 1));
        size_t k = i + 2;
        if (k < tv.size() && tv.isSymbol(k, "(")) {
            const size_t cp = tv.skipParen(k);
            if (cp >= tv.size())
                break;
            k = cp + 1;
        }
        // Scan until IS / AS (definition) or ';' (forward declaration)
        size_t isAsIdx = tv.size();
        for (; k < tv.size(); ++k) {
            if (tv.isWord(k, "IS") || tv.isWord(k, "AS")) {
                isAsIdx = k;
                break;
            }
            if (tv.isSymbol(k, ";"))
                break;
        }
        if (isAsIdx == tv.size())
            continue; // forward declaration only

        const QString headerPart = tv.sliceBytes(tv.sig[i].begin, tv.sig[isAsIdx].end).trimmed();
        // Find matching BEGIN ... END; (accounting for nested BEGIN/IF/CASE/LOOP/FOR/WHILE)
        size_t beginIdx = tv.size();
        for (size_t j = isAsIdx + 1; j < tv.size(); ++j) {
            if (tv.isWord(j, "BEGIN")) {
                beginIdx = j;
                break;
            }
        }
        if (beginIdx == tv.size())
            continue;
        int depth = 1;
        size_t endIdx = tv.size();
        bool afterEnd = false;
        for (size_t j = beginIdx + 1; j < tv.size(); ++j) {
            if (afterEnd) {
                if (tv.isWord(j, "IF") || tv.isWord(j, "CASE") || tv.isWord(j, "LOOP")) {
                    afterEnd = false;
                    continue;
                }
                afterEnd = false;
            }
            if (tv.isWord(j, "BEGIN") || tv.isWord(j, "IF") || tv.isWord(j, "CASE") || tv.isWord(j, "LOOP")) {
                ++depth;
            } else if (tv.isWord(j, "END")) {
                --depth;
                afterEnd = true;
                if (depth == 0) {
                    endIdx = j;
                    break;
                }
            }
        }
        if (endIdx == tv.size())
            continue;
        size_t stmtEnd = endIdx;
        if (stmtEnd + 1 < tv.size() && tv.isIdentLike(stmtEnd + 1) &&
            stripIdentQuotes(tv.raw(stmtEnd + 1)).compare(memName, Qt::CaseInsensitive) == 0) {
            ++stmtEnd;
        }
        if (stmtEnd + 1 < tv.size() && tv.isSymbol(stmtEnd + 1, ";"))
            ++stmtEnd;

        // Drop PL/SQL trailing routine label after END (e.g. "END get_bonus;" -> "END;") for SQL-PSM/PL/pgSQL targets.
        const QString declsAndBody = tv.sliceBytes(tv.sig[isAsIdx].end, tv.sig[endIdx].end).trimmed() + QLatin1Char(';');
        membersOut.push_back({isFunc, memName, headerPart, declsAndBody});
        i = stmtEnd;
    }
    if (!inFirstMember)
        parsePackageStateVars(bodySection, stateVarsOut);
}

} // namespace

QString decomposePackageForTarget(const QString &sourceDdl,
                                  DatabaseKind sourceKind,
                                  DatabaseKind targetKind,
                                  const migration_proc::ProceduralConversionContext *procCtx,
                                  QStringList &notes,
                                  DdlConversionStatus &status) {
    const QString trimmed = sourceDdl.trimmed();
    if (trimmed.isEmpty())
        return {};

    // Extract package header(s): optional spec + body.
    static const QRegularExpression pkgHdrRx(
        QStringLiteral("(?is)\\bCREATE\\s+(?:OR\\s+REPLACE\\s+)?PACKAGE\\s+(BODY\\s+)?(?:([\"A-Za-z_][\"A-Za-z0-9_$#]*)\\s*\\.\\s*)?([\"A-Za-z_][\"A-Za-z0-9_$#]*)\\s+(?:IS|AS)\\b"));
    QString schema;
    QString pkgName;
    QString specSection;
    QString bodySection;

    auto it = pkgHdrRx.globalMatch(trimmed);
    QVector<QRegularExpressionMatch> matches;
    while (it.hasNext())
        matches.append(it.next());
    if (matches.isEmpty())
        return {};

    for (int idx = 0; idx < matches.size(); ++idx) {
        const auto &m = matches[idx];
        const bool isBody = !m.captured(1).trimmed().isEmpty();
        if (schema.isEmpty() && !m.captured(2).trimmed().isEmpty())
            schema = stripIdentQuotes(m.captured(2));
        if (pkgName.isEmpty())
            pkgName = stripIdentQuotes(m.captured(3));
        const int bodyStart = m.capturedEnd();
        const int bodyEnd = (idx + 1 < matches.size()) ? matches[idx + 1].capturedStart() : trimmed.size();
        QString chunk = trimmed.mid(bodyStart, bodyEnd - bodyStart).trimmed();
        // Strip trailing SQL*Plus '/' and final END [pkgName];
        chunk.remove(QRegularExpression(QStringLiteral("(?m)^[ \\t]*/[ \\t]*\\s*$")));
        chunk.remove(QRegularExpression(QStringLiteral("(?is)\\bEND\\s+(?:[\"]?%1[\"]?\\s*)?;\\s*$")
                                            .arg(QRegularExpression::escape(pkgName))));
        if (isBody)
            bodySection = chunk.trimmed();
        else
            specSection = chunk.trimmed();
    }

    QStringList stateVars;
    if (!specSection.isEmpty())
        parsePackageStateVars(specSection, stateVars);

    QVector<PackageMember> members;
    if (!bodySection.isEmpty())
        parsePackageBodyMembers(bodySection, sourceKind, members, stateVars);

    if (members.isEmpty()) {
        if (!stateVars.isEmpty()) {
            addUniqueNote(notes, quesail::trText(
                QStringLiteral("目标库不支持原生 PACKAGE，包 %1 含包级状态变量/常量（%2），请改为会话变量或配置表"))
                .arg(pkgName, stateVars.join(QStringLiteral(", "))));
            escalateStatus(status, DdlConversionStatus::ManualRequired);
            return {};
        }
        addUniqueNote(notes, QStringLiteral("目标库不支持原生 PACKAGE，包规范头（仅前向声明）已跳过，具体实现随 PACKAGE BODY 拆解为独立例程"));
        escalateStatus(status, DdlConversionStatus::Skippable);
        return {};
    }

    QHash<QString, QString> memberMap;
    QStringList emittedNames;
    for (const auto &mem : members) {
        const QString flatName = QStringLiteral("%1__%2").arg(pkgName, mem.name);
        memberMap.insert(mem.name.toCaseFolded(), flatName);
        emittedNames.append(flatName);
    }

    QStringList convertedMembers;
    bool anyManual = false;
    for (const auto &mem : members) {
        const QString flatName = memberMap.value(mem.name.toCaseFolded());
        const QString qualFlat = schema.isEmpty() ? flatName : QStringLiteral("%1.%2").arg(schema, flatName);
        QString header = mem.headerSql;
        const QRegularExpression renameRx(
            QStringLiteral("(?i)^((?:PROCEDURE|FUNCTION)\\s+)(?:[\"]?%1[\"]?)").arg(QRegularExpression::escape(mem.name)));
        header.replace(renameRx, QStringLiteral("\\1%1").arg(qualFlat));
        const QString body = rewriteIntraPackageCalls(mem.bodySql, sourceKind, pkgName, memberMap);
        const QString memberDdl = QStringLiteral("CREATE OR REPLACE %1\n%2").arg(header, body);
        const MigrationObjectKind mKind = mem.isFunction ? MigrationObjectKind::Function : MigrationObjectKind::Procedure;

        QStringList mNotes;
        auto mStatus = DdlConversionStatus::AutoSuccess;
        const QString outSql = convertObjectDdlWithContext(memberDdl, mKind, sourceKind, targetKind, procCtx, mNotes, mStatus);
        if (!outSql.trimmed().isEmpty())
            convertedMembers.append(outSql.trimmed());
        if (mStatus == DdlConversionStatus::ManualRequired)
            anyManual = true;
        for (const QString &n : mNotes) {
            if (notes.size() < 24)
                addUniqueNote(notes, n);
        }
    }

    if (!stateVars.isEmpty()) {
        addUniqueNote(notes, quesail::trText(
            QStringLiteral("程序包 %1 含包级状态变量（%2），拆解后需改为会话变量或状态表"))
            .arg(pkgName, stateVars.join(QStringLiteral(", "))));
    }
    addUniqueNote(notes, quesail::trText(
        QStringLiteral("目标库不支持原生 PACKAGE，已将程序包 %1 自动拆解为 %2 个独立例程（%3）"))
        .arg(pkgName)
        .arg(members.size())
        .arg(emittedNames.join(QStringLiteral(", "))));
    escalateStatus(status, anyManual ? DdlConversionStatus::ManualRequired : DdlConversionStatus::Warning);
    return convertedMembers.join(QStringLiteral("\n\n"));
}

} // namespace migration_pkg
} // namespace quesail
