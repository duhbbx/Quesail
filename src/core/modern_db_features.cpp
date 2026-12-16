#include "quesail/modern_db_features.hpp"

#include "quesail/catalog.hpp"
#include "quesail/i18n.hpp"

#include <QRegularExpression>
#include <QStringList>

#include <algorithm>
#include <cmath>
#include <limits>

namespace quesail {
namespace {

bool mysqlVersionAtLeast(int major, int minor, int patch, int reqMajor, int reqMinor, int reqPatch) {
    const qint64 cur = static_cast<qint64>(major) * 1000000LL + static_cast<qint64>(minor) * 1000LL + patch;
    const qint64 req = static_cast<qint64>(reqMajor) * 1000000LL + static_cast<qint64>(reqMinor) * 1000LL + reqPatch;
    return cur >= req;
}

QString mysqlVersionText(int major, int minor, int patch) {
    return QStringLiteral("%1.%2.%3").arg(major).arg(minor).arg(patch);
}

QString stripSqlComments(const QString &sql) {
    QString out;
    out.reserve(sql.size());
    const int n = sql.size();
    bool inSingle = false;
    bool inDouble = false;
    bool inBacktick = false;
    for (int i = 0; i < n; ++i) {
        const QChar c = sql.at(i);
        const QChar next = (i + 1 < n) ? sql.at(i + 1) : QChar();
        if (inSingle) {
            out.append(c);
            if (c == QLatin1Char('\\') && i + 1 < n) {
                out.append(sql.at(++i));
            } else if (c == QLatin1Char('\'') && next == QLatin1Char('\'')) {
                out.append(sql.at(++i));
            } else if (c == QLatin1Char('\'')) {
                inSingle = false;
            }
            continue;
        }
        if (inDouble) {
            out.append(c);
            if (c == QLatin1Char('"') && next == QLatin1Char('"')) {
                out.append(sql.at(++i));
            } else if (c == QLatin1Char('"')) {
                inDouble = false;
            }
            continue;
        }
        if (inBacktick) {
            out.append(c);
            if (c == QLatin1Char('`') && next == QLatin1Char('`')) {
                out.append(sql.at(++i));
            } else if (c == QLatin1Char('`')) {
                inBacktick = false;
            }
            continue;
        }
        if (c == QLatin1Char('-') && next == QLatin1Char('-')) {
            while (i < n && sql.at(i) != QLatin1Char('\n'))
                ++i;
            out.append(QLatin1Char(' '));
            continue;
        }
        if (c == QLatin1Char('#')) {
            while (i < n && sql.at(i) != QLatin1Char('\n'))
                ++i;
            out.append(QLatin1Char(' '));
            continue;
        }
        if (c == QLatin1Char('/') && next == QLatin1Char('*')) {
            i += 2;
            while (i + 1 < n && !(sql.at(i) == QLatin1Char('*') && sql.at(i + 1) == QLatin1Char('/')))
                ++i;
            if (i + 1 < n)
                ++i;
            out.append(QLatin1Char(' '));
            continue;
        }
        if (c == QLatin1Char('\''))
            inSingle = true;
        else if (c == QLatin1Char('"'))
            inDouble = true;
        else if (c == QLatin1Char('`'))
            inBacktick = true;
        out.append(c);
    }
    return out;
}

QString maskQuotedAndParenContent(const QString &clause) {
    QString out;
    out.reserve(clause.size());
    int parenDepth = 0;
    bool inSingle = false;
    bool inDouble = false;
    bool inBacktick = false;
    const int n = clause.size();
    for (int i = 0; i < n; ++i) {
        const QChar c = clause.at(i);
        const QChar next = (i + 1 < n) ? clause.at(i + 1) : QChar();
        if (inSingle) {
            if (c == QLatin1Char('\\') && i + 1 < n)
                ++i;
            else if (c == QLatin1Char('\'') && next == QLatin1Char('\''))
                ++i;
            else if (c == QLatin1Char('\''))
                inSingle = false;
            out.append(QLatin1Char(' '));
            continue;
        }
        if (inDouble) {
            if (c == QLatin1Char('"') && next == QLatin1Char('"'))
                ++i;
            else if (c == QLatin1Char('"'))
                inDouble = false;
            out.append(QLatin1Char(' '));
            continue;
        }
        if (inBacktick) {
            if (c == QLatin1Char('`') && next == QLatin1Char('`'))
                ++i;
            else if (c == QLatin1Char('`'))
                inBacktick = false;
            out.append(QLatin1Char(' '));
            continue;
        }
        if (c == QLatin1Char('\'')) {
            inSingle = true;
            out.append(QLatin1Char(' '));
            continue;
        }
        if (c == QLatin1Char('"')) {
            inDouble = true;
            out.append(QLatin1Char(' '));
            continue;
        }
        if (c == QLatin1Char('`')) {
            inBacktick = true;
            out.append(QLatin1Char(' '));
            continue;
        }
        if (c == QLatin1Char('(')) {
            ++parenDepth;
            out.append(QLatin1Char(' '));
            continue;
        }
        if (c == QLatin1Char(')')) {
            if (parenDepth > 0)
                --parenDepth;
            out.append(QLatin1Char(' '));
            continue;
        }
        out.append(parenDepth > 0 ? QLatin1Char(' ') : c);
    }
    return out;
}

QStringList splitTopLevelCommaClauses(const QString &body) {
    QStringList parts;
    int parenDepth = 0;
    bool inSingle = false;
    bool inDouble = false;
    bool inBacktick = false;
    int start = 0;
    const int n = body.size();
    for (int i = 0; i < n; ++i) {
        const QChar c = body.at(i);
        const QChar next = (i + 1 < n) ? body.at(i + 1) : QChar();
        if (inSingle) {
            if (c == QLatin1Char('\\') && i + 1 < n)
                ++i;
            else if (c == QLatin1Char('\'') && next == QLatin1Char('\''))
                ++i;
            else if (c == QLatin1Char('\''))
                inSingle = false;
            continue;
        }
        if (inDouble) {
            if (c == QLatin1Char('"') && next == QLatin1Char('"'))
                ++i;
            else if (c == QLatin1Char('"'))
                inDouble = false;
            continue;
        }
        if (inBacktick) {
            if (c == QLatin1Char('`') && next == QLatin1Char('`'))
                ++i;
            else if (c == QLatin1Char('`'))
                inBacktick = false;
            continue;
        }
        if (c == QLatin1Char('\''))
            inSingle = true;
        else if (c == QLatin1Char('"'))
            inDouble = true;
        else if (c == QLatin1Char('`'))
            inBacktick = true;
        else if (c == QLatin1Char('('))
            ++parenDepth;
        else if (c == QLatin1Char(')') && parenDepth > 0)
            --parenDepth;
        else if (c == QLatin1Char(',') && parenDepth == 0) {
            const QString piece = body.mid(start, i - start).trimmed();
            if (!piece.isEmpty())
                parts << piece;
            start = i + 1;
        }
    }
    const QString tail = body.mid(start).trimmed();
    if (!tail.isEmpty())
        parts << tail;
    return parts;
}

int algorithmSeverity(MysqlDdlAlgorithm algo) {
    switch (algo) {
    case MysqlDdlAlgorithm::Instant: return 1;
    case MysqlDdlAlgorithm::Inplace: return 2;
    case MysqlDdlAlgorithm::Copy: return 3;
    case MysqlDdlAlgorithm::Unknown: return 0;
    }
    return 0;
}

int lockSeverity(MysqlDdlLockLevel lock) {
    switch (lock) {
    case MysqlDdlLockLevel::None: return 1;
    case MysqlDdlLockLevel::Default: return 2;
    case MysqlDdlLockLevel::Shared: return 3;
    case MysqlDdlLockLevel::Exclusive: return 4;
    }
    return 0;
}

MysqlDdlLockImpact analyzeSingleAlterClause(const QString &clause,
                                            int mysqlMajor,
                                            int mysqlMinor,
                                            int mysqlPatch,
                                            bool &isModifierOnly) {
    isModifierOnly = false;
    MysqlDdlLockImpact impact;
    const QString upper = clause.simplified().toUpper();
    const QString topLevelUpper = maskQuotedAndParenContent(clause).simplified().toUpper();
    const QString verStr = mysqlVersionText(mysqlMajor, mysqlMinor, mysqlPatch);

    static const QRegularExpression algoModifierRe(QRegularExpression::anchoredPattern(
        QStringLiteral(R"(ALGORITHM\s*=\s*(DEFAULT|INSTANT|INPLACE|COPY))")));
    static const QRegularExpression lockModifierRe(QRegularExpression::anchoredPattern(
        QStringLiteral(R"(LOCK\s*=\s*(DEFAULT|NONE|SHARED|EXCLUSIVE))")));
    if (algoModifierRe.match(upper).hasMatch() || lockModifierRe.match(upper).hasMatch()) {
        isModifierOnly = true;
        return impact;
    }

    static const QRegularExpression rowFormatCompressedRe(
        QStringLiteral(R"(\bROW_FORMAT\s*=?\s*COMPRESSED\b)"));
    if (rowFormatCompressedRe.match(topLevelUpper).hasMatch()) {
        impact.algorithm = MysqlDdlAlgorithm::Copy;
        impact.lockLevel = MysqlDdlLockLevel::Shared;
        impact.triggersFullTableCopy = true;
        impact.blocksDml = true;
        impact.summary = trText(QStringLiteral("涉及 ROW_FORMAT=COMPRESSED，将退化为 COPY 并阻塞写入"));
        impact.detail = trText(QStringLiteral("MySQL %1 中压缩表（ROW_FORMAT=COMPRESSED）不支持 INSTANT 算法，修改行格式或在其上执行变更将触发整表重建与 LOCK=SHARED。"))
                            .arg(verStr);
        return impact;
    }

    static const QRegularExpression storedKeywordRe(QStringLiteral(R"(\bSTORED\b)"));
    if (storedKeywordRe.match(topLevelUpper).hasMatch()) {
        impact.algorithm = MysqlDdlAlgorithm::Copy;
        impact.lockLevel = MysqlDdlLockLevel::Shared;
        impact.triggersFullTableCopy = true;
        impact.blocksDml = true;
        impact.summary = trText(QStringLiteral("包含 STORED 生成列，将触发 COPY 全表拷贝"));
        impact.detail = trText(QStringLiteral("MySQL %1 不支持对 STORED 持久化生成列使用 INSTANT（仅 VIRTUAL 列支持），执行期间需要 LOCK=SHARED 并拷贝全表数据。"))
                            .arg(verStr);
        return impact;
    }

    static const QRegularExpression convertCharsetRe(
        QStringLiteral(R"(\bCONVERT\s+TO\s+CHARACTER\s+SET\b)"));
    if (convertCharsetRe.match(topLevelUpper).hasMatch()) {
        impact.algorithm = MysqlDdlAlgorithm::Copy;
        impact.lockLevel = MysqlDdlLockLevel::Shared;
        impact.triggersFullTableCopy = true;
        impact.blocksDml = true;
        impact.summary = trText(QStringLiteral("转换整表字符集，必须执行 COPY 并阻塞 DML"));
        impact.detail = trText(QStringLiteral("CONVERT TO CHARACTER SET 需要重写全部字符列与索引，MySQL %1 下将使用 ALGORITHM=COPY, LOCK=SHARED。"))
                            .arg(verStr);
        return impact;
    }

    static const QRegularExpression addPkRe(QStringLiteral(R"(^ADD\s+(?:CONSTRAINT\s+\S+\s+)?PRIMARY\s+KEY\b)"));
    if (addPkRe.match(topLevelUpper).hasMatch()) {
        impact.algorithm = MysqlDdlAlgorithm::Inplace;
        impact.lockLevel = MysqlDdlLockLevel::Shared;
        impact.triggersFullTableCopy = true;
        impact.blocksDml = true;
        impact.summary = trText(QStringLiteral("添加主键需重建聚簇索引，阻塞并发 DML"));
        impact.detail = trText(QStringLiteral("ADD PRIMARY KEY 会按新主键重排 InnoDB 聚簇索引并触发全表重建（INPLACE 需 LOCK=SHARED，若含 NULL 转 NOT NULL 则退化为 COPY）。"));
        return impact;
    }

    static const QRegularExpression dropPkRe(QStringLiteral(R"(^DROP\s+PRIMARY\s+KEY\b)"));
    if (dropPkRe.match(topLevelUpper).hasMatch()) {
        impact.algorithm = MysqlDdlAlgorithm::Copy;
        impact.lockLevel = MysqlDdlLockLevel::Shared;
        impact.triggersFullTableCopy = true;
        impact.blocksDml = true;
        impact.summary = trText(QStringLiteral("单独删除主键将触发 COPY 全表重建"));
        impact.detail = trText(QStringLiteral("InnoDB 表始终依赖聚簇索引组织存储，单独 DROP PRIMARY KEY 需要以 COPY + LOCK=SHARED 重建表。"));
        return impact;
    }

    static const QRegularExpression addIndexRe(
        QStringLiteral(R"(^ADD\s+(?:(UNIQUE|FULLTEXT|SPATIAL)\s+)?(?:INDEX|KEY)\b)"));
    const QRegularExpressionMatch idxMatch = addIndexRe.match(topLevelUpper);
    if (idxMatch.hasMatch()) {
        const QString kind = idxMatch.captured(1);
        if (kind == QLatin1String("FULLTEXT") || kind == QLatin1String("SPATIAL")) {
            impact.algorithm = MysqlDdlAlgorithm::Inplace;
            impact.lockLevel = MysqlDdlLockLevel::Shared;
            impact.triggersFullTableCopy = false;
            impact.blocksDml = true;
            impact.summary = trText(QStringLiteral("创建 %1 索引采用 INPLACE，但可能阻塞写入"))
                                 .arg(kind);
            impact.detail = trText(QStringLiteral("MySQL %1 创建 FULLTEXT/SPATIAL 索引会重建索引结构（首次添加 FULLTEXT 还会隐式重建 FTS_DOC_ID 列），并发写入可能被 LOCK=SHARED 阻塞。"))
                                .arg(verStr);
        } else {
            impact.algorithm = MysqlDdlAlgorithm::Inplace;
            impact.lockLevel = MysqlDdlLockLevel::None;
            impact.triggersFullTableCopy = false;
            impact.blocksDml = false;
            impact.summary = trText(QStringLiteral("二级索引操作可在线 INPLACE (LOCK=NONE) 完成"));
            impact.detail = trText(QStringLiteral("MySQL %1 支持在线构建普通/唯一二级索引（ALGORITHM=INPLACE, LOCK=NONE），不拷贝主表数据且允许并发读写。"))
                                .arg(verStr);
        }
        return impact;
    }

    static const QRegularExpression dropIndexRe(QStringLiteral(R"(^DROP\s+(?:INDEX|KEY)\b)"));
    if (dropIndexRe.match(topLevelUpper).hasMatch()) {
        impact.algorithm = MysqlDdlAlgorithm::Inplace;
        impact.lockLevel = MysqlDdlLockLevel::None;
        impact.triggersFullTableCopy = false;
        impact.blocksDml = false;
        impact.summary = trText(QStringLiteral("删除二级索引采用 INPLACE (LOCK=NONE)"));
        impact.detail = trText(QStringLiteral("DROP INDEX 仅释放二级索引元数据与树页，不阻塞并发 DML。"));
        return impact;
    }

    static const QRegularExpression renameColRe(QStringLiteral(R"(^RENAME\s+COLUMN\b)"));
    static const QRegularExpression setDropDefaultRe(
        QStringLiteral(R"(^ALTER\s+(?:COLUMN\s+)?\S+\s+(?:SET|DROP)\s+DEFAULT\b)"));
    static const QRegularExpression renameTableOrIdxRe(
        QStringLiteral(R"(^RENAME\s+(?:TO|AS|INDEX|KEY)\b)"));
    if (renameColRe.match(topLevelUpper).hasMatch() ||
        setDropDefaultRe.match(topLevelUpper).hasMatch() ||
        renameTableOrIdxRe.match(topLevelUpper).hasMatch()) {
        impact.algorithm = MysqlDdlAlgorithm::Instant;
        impact.lockLevel = MysqlDdlLockLevel::None;
        impact.triggersFullTableCopy = false;
        impact.blocksDml = false;
        impact.summary = trText(QStringLiteral("纯元数据变更，可直接 INSTANT (LOCK=NONE)"));
        impact.detail = trText(QStringLiteral("MySQL %1 中重命名列/索引或修改列默认值仅更新数据字典元数据，瞬间完成且零表拷贝。"))
                            .arg(verStr);
        return impact;
    }

    static const QRegularExpression addColRe(QStringLiteral(R"(^ADD\s+(?:COLUMN\s+)?)"));
    static const QRegularExpression hasConstraintRe(QStringLiteral(R"(^ADD\s+(?:CONSTRAINT\b|FOREIGN\s+KEY\b|UNIQUE\b|CHECK\b))"));
    if (addColRe.match(topLevelUpper).hasMatch() && !hasConstraintRe.match(topLevelUpper).hasMatch()) {
        if (topLevelUpper.contains(QRegularExpression(QStringLiteral(R"(\bAUTO_INCREMENT\b)")))) {
            impact.algorithm = MysqlDdlAlgorithm::Inplace;
            impact.lockLevel = MysqlDdlLockLevel::Shared;
            impact.triggersFullTableCopy = true;
            impact.blocksDml = true;
            impact.summary = trText(QStringLiteral("新增 AUTO_INCREMENT 列不支持 INSTANT，需重建并加共享锁"));
            impact.detail = trText(QStringLiteral("MySQL %1 不支持对自增列使用 INSTANT，添加 AUTO_INCREMENT 列需要 INPLACE + LOCK=SHARED 重建表。"))
                                .arg(verStr);
            return impact;
        }
        static const QRegularExpression firstAfterRe(QStringLiteral(R"(\b(?:FIRST|AFTER)\b)"));
        const bool nonTail = firstAfterRe.match(topLevelUpper).hasMatch();
        if (nonTail) {
            if (mysqlVersionAtLeast(mysqlMajor, mysqlMinor, mysqlPatch, 8, 0, 29)) {
                impact.algorithm = MysqlDdlAlgorithm::Instant;
                impact.lockLevel = MysqlDdlLockLevel::None;
                impact.triggersFullTableCopy = false;
                impact.blocksDml = false;
                impact.summary = trText(QStringLiteral("中间位置加列在 MySQL 8.0.29+ 支持 INSTANT (LOCK=NONE)"));
                impact.detail = trText(QStringLiteral("MySQL %1 支持通过行版本元数据在 FIRST / AFTER 位置即时加列，无需整表重建且不阻塞 DML。"))
                                    .arg(verStr);
            } else {
                impact.algorithm = MysqlDdlAlgorithm::Inplace;
                impact.lockLevel = MysqlDdlLockLevel::None;
                impact.triggersFullTableCopy = true;
                impact.blocksDml = false;
                impact.summary = trText(QStringLiteral("MySQL 8.0.29 前 FIRST/AFTER 加列退化为 INPLACE 重建表"));
                impact.detail = trText(QStringLiteral("当前目标版本为 MySQL %1（低于 8.0.29），在非末尾位置添加列无法使用 INSTANT，虽可 LOCK=NONE 但会触发全表 INPLACE 重建；若可追加到表尾则可立即 INSTANT。"))
                                    .arg(verStr);
            }
            return impact;
        }
        if (mysqlVersionAtLeast(mysqlMajor, mysqlMinor, mysqlPatch, 8, 0, 12)) {
            impact.algorithm = MysqlDdlAlgorithm::Instant;
            impact.lockLevel = MysqlDdlLockLevel::None;
            impact.triggersFullTableCopy = false;
            impact.blocksDml = false;
            impact.summary = trText(QStringLiteral("表尾追加列支持 INSTANT (LOCK=NONE) 无锁瞬间完成"));
            impact.detail = trText(QStringLiteral("MySQL %1（>= 8.0.12）表尾 ADD COLUMN 仅写入数据字典元数据，不拷贝表数据、不阻塞 DML。注意单表最多支持 64 次 INSTANT 行版本变更。"))
                                .arg(verStr);
        } else {
            impact.algorithm = MysqlDdlAlgorithm::Inplace;
            impact.lockLevel = MysqlDdlLockLevel::None;
            impact.triggersFullTableCopy = true;
            impact.blocksDml = false;
            impact.summary = trText(QStringLiteral("MySQL 8.0.12 前表尾加列需 INPLACE 重建表"));
            impact.detail = trText(QStringLiteral("MySQL %1 尚未引入 INSTANT 算法，ADD COLUMN 需要在线 INPLACE 重建表。"))
                                .arg(verStr);
        }
        return impact;
    }

    static const QRegularExpression dropColRe(QStringLiteral(R"(^DROP\s+(?:COLUMN\s+)?)"));
    if (dropColRe.match(topLevelUpper).hasMatch()) {
        if (mysqlVersionAtLeast(mysqlMajor, mysqlMinor, mysqlPatch, 8, 0, 29)) {
            impact.algorithm = MysqlDdlAlgorithm::Instant;
            impact.lockLevel = MysqlDdlLockLevel::None;
            impact.triggersFullTableCopy = false;
            impact.blocksDml = false;
            impact.summary = trText(QStringLiteral("MySQL 8.0.29+ 删除普通列支持 INSTANT (LOCK=NONE)"));
            impact.detail = trText(QStringLiteral("MySQL %1 支持通过行版本元数据即时删除列（前提：非主键、未被索引或外键引用，且表未达 64 次行版本上限）。"))
                                .arg(verStr);
        } else {
            impact.algorithm = MysqlDdlAlgorithm::Inplace;
            impact.lockLevel = MysqlDdlLockLevel::None;
            impact.triggersFullTableCopy = true;
            impact.blocksDml = false;
            impact.summary = trText(QStringLiteral("MySQL 8.0.29 前 DROP COLUMN 需 INPLACE 全表重建"));
            impact.detail = trText(QStringLiteral("MySQL %1 不支持 INSTANT DROP COLUMN，执行期间需在线 INPLACE 重建整表（LOCK=NONE）。"))
                                .arg(verStr);
        }
        return impact;
    }

    static const QRegularExpression modifyChangeColRe(
        QStringLiteral(R"(^(?:MODIFY|CHANGE)\s+(?:COLUMN\s+)?)"));
    if (modifyChangeColRe.match(topLevelUpper).hasMatch()) {
        static const QRegularExpression charsetRe(
            QStringLiteral(R"(\b(?:CHARACTER\s+SET|CHARSET|COLLATE)\b)"));
        if (charsetRe.match(topLevelUpper).hasMatch()) {
            impact.algorithm = MysqlDdlAlgorithm::Copy;
            impact.lockLevel = MysqlDdlLockLevel::Shared;
            impact.triggersFullTableCopy = true;
            impact.blocksDml = true;
            impact.summary = trText(QStringLiteral("修改列字符集/排序规则将触发 COPY (LOCK=SHARED)"));
            impact.detail = trText(QStringLiteral("MODIFY/CHANGE COLUMN 同时变更字符集或排序规则时必须重写全表行记录与相关索引，需使用 ALGORITHM=COPY, LOCK=SHARED。"));
            return impact;
        }
        static const QRegularExpression varcharRe(QStringLiteral(R"(\bVARCHAR\s*\(\s*(\d+)\s*\))"));
        const QRegularExpressionMatch vcMatch = varcharRe.match(upper);
        if (vcMatch.hasMatch()) {
            const int len = vcMatch.captured(1).toInt();
            if (len <= 255) {
                impact.algorithm = MysqlDdlAlgorithm::Inplace;
                impact.lockLevel = MysqlDdlLockLevel::None;
                impact.triggersFullTableCopy = false;
                impact.blocksDml = false;
                impact.summary = trText(QStringLiteral("VARCHAR(%1) 同长度字节边界扩展支持 INPLACE (LOCK=NONE)"))
                                     .arg(len);
                impact.detail = trText(QStringLiteral("未修改字符集且扩展后的 VARCHAR 字节上限未跨 255 字节前缀边界时（注意 utf8mb4 下 63 字符即达 252 字节），MySQL %1 仅更新元数据 INPLACE 完成；若从 <=255 跨到 >=256 字节或缩窄列宽则会退化为 COPY。"))
                                    .arg(verStr);
            } else {
                impact.algorithm = MysqlDdlAlgorithm::Copy;
                impact.lockLevel = MysqlDdlLockLevel::Shared;
                impact.triggersFullTableCopy = true;
                impact.blocksDml = true;
                impact.summary = trText(QStringLiteral("VARCHAR(%1) 可能跨越 255->256 字节边界，按 COPY (LOCK=SHARED) 预警"))
                                     .arg(len);
                impact.detail = trText(QStringLiteral("VARCHAR 长度前缀在 255 字节以下占 1 字节、>=256 字节占 2 字节。若原列 <=255 字节扩展到 VARCHAR(%1)，MySQL %2 必须执行 ALGORITHM=COPY, LOCK=SHARED 拷贝全表；仅当原列本就 >=256 字节且未改字符集时才可 INPLACE。"))
                                    .arg(len)
                                    .arg(verStr);
            }
            return impact;
        }
        impact.algorithm = MysqlDdlAlgorithm::Copy;
        impact.lockLevel = MysqlDdlLockLevel::Shared;
        impact.triggersFullTableCopy = true;
        impact.blocksDml = true;
        impact.summary = trText(QStringLiteral("变更列数据类型必须执行 COPY (LOCK=SHARED)"));
        impact.detail = trText(QStringLiteral("修改列类型（如 INT 转 BIGINT、调整 DECIMAL 精度等）在 MySQL %1 中无法在线 INPLACE，将锁定写入并拷贝整表，大表建议改用 gh-ost / pt-online-schema-change。"))
                            .arg(verStr);
        return impact;
    }

    static const QRegularExpression foreignKeyRe(QStringLiteral(R"(^ADD\s+(?:CONSTRAINT\s+\S+\s+)?FOREIGN\s+KEY\b)"));
    if (foreignKeyRe.match(topLevelUpper).hasMatch()) {
        impact.algorithm = MysqlDdlAlgorithm::Inplace;
        impact.lockLevel = MysqlDdlLockLevel::None;
        impact.triggersFullTableCopy = false;
        impact.blocksDml = false;
        impact.summary = trText(QStringLiteral("添加外键约束在 foreign_key_checks=0 时可 INPLACE (LOCK=NONE)"));
        impact.detail = trText(QStringLiteral("若会话保持 foreign_key_checks=1，添加外键可能退化为 COPY；关闭校验后可执行 INPLACE (LOCK=NONE)。"));
        return impact;
    }

    impact.algorithm = MysqlDdlAlgorithm::Unknown;
    impact.lockLevel = MysqlDdlLockLevel::Default;
    impact.summary = trText(QStringLiteral("未识别明确的 ALTER 子句，请核对目标表结构与线上执行计划"));
    impact.detail = trText(QStringLiteral("当前语句未匹配常见 INSTANT / INPLACE / COPY 规则，建议在预发库通过 ALGORITHM=INSTANT / INPLACE 测试验证。"));
    return impact;
}

QString normalizeSuggestedAlterSql(const QString &rawSql,
                                     MysqlDdlAlgorithm algo,
                                     MysqlDdlLockLevel lock) {
    QString base = rawSql.trimmed();
    while (base.endsWith(QLatin1Char(';')))
        base.chop(1);
    base = base.trimmed();
    if (base.isEmpty())
        return {};

    // Remove existing ALGORITHM=... or LOCK=... clauses before appending normalized recommendation.
    static const QRegularExpression trailingAlgoRe(
        QStringLiteral(R"(,?\s*\b(?:ALGORITHM|LOCK)\s*=\s*(?:DEFAULT|INSTANT|INPLACE|COPY|NONE|SHARED|EXCLUSIVE)\b)"),
        QRegularExpression::CaseInsensitiveOption);
    base.remove(trailingAlgoRe);
    base = base.trimmed();
    while (base.endsWith(QLatin1Char(',')))
        base.chop(1);
    base = base.trimmed();

    QString algoText;
    switch (algo) {
    case MysqlDdlAlgorithm::Instant: algoText = QStringLiteral("ALGORITHM=INSTANT"); break;
    case MysqlDdlAlgorithm::Inplace: algoText = QStringLiteral("ALGORITHM=INPLACE"); break;
    case MysqlDdlAlgorithm::Copy: algoText = QStringLiteral("ALGORITHM=COPY"); break;
    case MysqlDdlAlgorithm::Unknown: return base + QLatin1Char(';');
    }

    QString lockText = QStringLiteral("LOCK=DEFAULT");
    switch (lock) {
    case MysqlDdlLockLevel::None: lockText = QStringLiteral("LOCK=NONE"); break;
    case MysqlDdlLockLevel::Shared: lockText = QStringLiteral("LOCK=SHARED"); break;
    case MysqlDdlLockLevel::Exclusive: lockText = QStringLiteral("LOCK=EXCLUSIVE"); break;
    case MysqlDdlLockLevel::Default: lockText = QStringLiteral("LOCK=DEFAULT"); break;
    }

    QString result = QStringLiteral("%1,\n  %2, %3;").arg(base, algoText, lockText);
    if (algo == MysqlDdlAlgorithm::Copy) {
        result += QLatin1Char('\n') +
                  trText(QStringLiteral("-- 提示：检测到全表拷贝风险，生产大表建议使用 gh-ost 或 pt-online-schema-change 在线变更。"));
    }
    return result;
}

QString quotePgQualified(const QString &schema, const QString &object) {
    const QString cleanObject = object.trimmed();
    const QString qObj = quoteIdentifier(cleanObject.isEmpty() ? QStringLiteral("target_table") : cleanObject,
                                         DatabaseKind::PostgreSQL);
    const QString cleanSchema = schema.trimmed();
    if (cleanSchema.isEmpty())
        return qObj;
    return quoteIdentifier(cleanSchema, DatabaseKind::PostgreSQL) + QLatin1Char('.') + qObj;
}

QString quoteOracleQualified(const QString &schema, const QString &object) {
    const QString cleanObject = object.trimmed();
    const QString qObj = quoteIdentifier(cleanObject.isEmpty() ? QStringLiteral("TARGET_OBJECT") : cleanObject,
                                         DatabaseKind::Oracle);
    const QString cleanSchema = schema.trimmed();
    if (cleanSchema.isEmpty())
        return qObj;
    return quoteIdentifier(cleanSchema, DatabaseKind::Oracle) + QLatin1Char('.') + qObj;
}

QString escapeSqlStringLiteral(QString value) {
    value.replace(QLatin1Char('\''), QStringLiteral("''"));
    return value;
}

QString makeSafeIndexIdent(const QString &prefix, const QString &table, const QString &column) {
    auto sanitize = [](QString text) {
        text = text.trimmed().toLower();
        text.replace(QRegularExpression(QStringLiteral("[^a-z0-9_]+")), QStringLiteral("_"));
        while (text.startsWith(QLatin1Char('_')))
            text.remove(0, 1);
        while (text.endsWith(QLatin1Char('_')))
            text.chop(1);
        return text.isEmpty() ? QStringLiteral("obj") : text;
    };
    QString raw = QStringLiteral("%1_%2_%3").arg(prefix, sanitize(table), sanitize(column));
    if (raw.size() > 60)
        raw = raw.left(60);
    return quoteIdentifier(raw, DatabaseKind::PostgreSQL);
}

QString makeSafeOracleIndexIdent(const QString &prefix, const QString &table, const QString &column) {
    auto sanitize = [](QString text) {
        text = text.trimmed().toUpper();
        text.replace(QRegularExpression(QStringLiteral("[^A-Z0-9_]+")), QStringLiteral("_"));
        while (text.startsWith(QLatin1Char('_')))
            text.remove(0, 1);
        while (text.endsWith(QLatin1Char('_')))
            text.chop(1);
        return text.isEmpty() ? QStringLiteral("OBJ") : text;
    };
    QString raw = QStringLiteral("%1_%2_%3").arg(prefix, sanitize(table), sanitize(column));
    if (raw.size() > 30)
        raw = raw.left(30);
    return quoteIdentifier(raw, DatabaseKind::Oracle);
}

class WktParser {
public:
    explicit WktParser(const QString &input) : src_(input.trimmed()) {}

    ParsedWktGeometry parse() {
        ParsedWktGeometry out;
        if (src_.isEmpty()) {
            out.error = trText(QStringLiteral("WKT 几何文本为空"));
            return out;
        }

        // Strip optional EWKT SRID=4326; prefix cleanly.
        static const QRegularExpression ewktPrefixRe(
            QStringLiteral(R"(^\s*SRID\s*=\s*-?\d+\s*;\s*)"),
            QRegularExpression::CaseInsensitiveOption);
        const QRegularExpressionMatch ewktMatch = ewktPrefixRe.match(src_);
        if (ewktMatch.hasMatch())
            pos_ = ewktMatch.capturedLength();

        skipWhitespace();
        const QString typeWord = readIdentifier().toUpper();
        if (typeWord.isEmpty()) {
            out.error = trText(QStringLiteral("缺少 WKT 几何类型关键字"));
            return out;
        }

        // Optional dimension specifier (Z / M / ZM)
        skipWhitespace();
        const int savedPos = pos_;
        const QString maybeDim = readIdentifier().toUpper();
        if (maybeDim != QLatin1String("Z") && maybeDim != QLatin1String("M") &&
            maybeDim != QLatin1String("ZM") && maybeDim != QLatin1String("EMPTY")) {
            pos_ = savedPos;
        } else if (maybeDim == QLatin1String("EMPTY")) {
            out.error = trText(QStringLiteral("暂不支持空几何对象 (EMPTY)"));
            return out;
        }

        out.typeName = typeWord;
        if (typeWord == QLatin1String("POINT")) {
            if (!expectChar(QLatin1Char('('))) {
                out.error = trText(QStringLiteral("POINT 缺少左括号 '('"));
                return out;
            }
            GeoPoint pt;
            if (!readPoint(pt)) {
                out.error = error_.isEmpty() ? trText(QStringLiteral("POINT 坐标格式无效")) : error_;
                return out;
            }
            if (!expectChar(QLatin1Char(')'))) {
                out.error = trText(QStringLiteral("POINT 缺少右括号 ')'"));
                return out;
            }
            out.shapes.append({pt});
        } else if (typeWord == QLatin1String("LINESTRING")) {
            QVector<GeoPoint> line;
            if (!readPointSequence(line) || line.size() < 2) {
                out.error = error_.isEmpty() ? trText(QStringLiteral("LINESTRING 至少需要 2 个有效坐标点")) : error_;
                return out;
            }
            out.shapes.append(line);
        } else if (typeWord == QLatin1String("POLYGON")) {
            if (!readPolygonRings(out.shapes)) {
                out.error = error_.isEmpty() ? trText(QStringLiteral("POLYGON 环坐标格式无效")) : error_;
                return out;
            }
        } else if (typeWord == QLatin1String("MULTIPOINT")) {
            if (!readMultiPoint(out.shapes)) {
                out.error = error_.isEmpty() ? trText(QStringLiteral("MULTIPOINT 坐标格式无效")) : error_;
                return out;
            }
        } else if (typeWord == QLatin1String("MULTILINESTRING")) {
            if (!readMultiLineString(out.shapes)) {
                out.error = error_.isEmpty() ? trText(QStringLiteral("MULTILINESTRING 坐标格式无效")) : error_;
                return out;
            }
        } else if (typeWord == QLatin1String("MULTIPOLYGON")) {
            if (!readMultiPolygon(out.shapes)) {
                out.error = error_.isEmpty() ? trText(QStringLiteral("MULTIPOLYGON 坐标格式无效")) : error_;
                return out;
            }
        } else {
            out.error = trText(QStringLiteral("不支持的 WKT 几何类型: %1")).arg(typeWord);
            return out;
        }

        skipWhitespace();
        if (pos_ < src_.size()) {
            out.error = trText(QStringLiteral("WKT 尾部存在多余字符"));
            return out;
        }

        if (out.shapes.isEmpty()) {
            out.error = trText(QStringLiteral("WKT 未包含任何有效几何顶点"));
            return out;
        }

        double minX = std::numeric_limits<double>::infinity();
        double minY = std::numeric_limits<double>::infinity();
        double maxX = -std::numeric_limits<double>::infinity();
        double maxY = -std::numeric_limits<double>::infinity();
        int totalPoints = 0;
        for (const auto &shape : out.shapes) {
            for (const auto &pt : shape) {
                minX = std::min(minX, pt.x);
                minY = std::min(minY, pt.y);
                maxX = std::max(maxX, pt.x);
                maxY = std::max(maxY, pt.y);
                ++totalPoints;
            }
        }
        if (totalPoints == 0) {
            out.error = trText(QStringLiteral("WKT 未包含任何有效坐标点"));
            return out;
        }
        out.minX = minX;
        out.minY = minY;
        out.maxX = maxX;
        out.maxY = maxY;
        out.valid = true;
        return out;
    }

private:
    void skipWhitespace() {
        while (pos_ < src_.size() && src_.at(pos_).isSpace())
            ++pos_;
    }

    QChar peek() const {
        return pos_ < src_.size() ? src_.at(pos_) : QChar();
    }

    bool expectChar(QChar ch) {
        skipWhitespace();
        if (pos_ < src_.size() && src_.at(pos_) == ch) {
            ++pos_;
            return true;
        }
        return false;
    }

    QString readIdentifier() {
        skipWhitespace();
        const int start = pos_;
        while (pos_ < src_.size() && src_.at(pos_).isLetter())
            ++pos_;
        return src_.mid(start, pos_ - start);
    }

    bool readNumber(double &out) {
        skipWhitespace();
        const int start = pos_;
        if (pos_ < src_.size() && (src_.at(pos_) == QLatin1Char('+') || src_.at(pos_) == QLatin1Char('-')))
            ++pos_;
        bool sawDigit = false;
        while (pos_ < src_.size() && src_.at(pos_).isDigit()) {
            sawDigit = true;
            ++pos_;
        }
        if (pos_ < src_.size() && src_.at(pos_) == QLatin1Char('.')) {
            ++pos_;
            while (pos_ < src_.size() && src_.at(pos_).isDigit()) {
                sawDigit = true;
                ++pos_;
            }
        }
        if (sawDigit && pos_ < src_.size() &&
            (src_.at(pos_) == QLatin1Char('e') || src_.at(pos_) == QLatin1Char('E'))) {
            ++pos_;
            if (pos_ < src_.size() && (src_.at(pos_) == QLatin1Char('+') || src_.at(pos_) == QLatin1Char('-')))
                ++pos_;
            bool expDigit = false;
            while (pos_ < src_.size() && src_.at(pos_).isDigit()) {
                expDigit = true;
                ++pos_;
            }
            if (!expDigit)
                return false;
        }
        if (!sawDigit)
            return false;
        bool ok = false;
        const double val = src_.mid(start, pos_ - start).toDouble(&ok);
        if (!ok || !std::isfinite(val))
            return false;
        out = val;
        return true;
    }

    bool readPoint(GeoPoint &pt) {
        if (!readNumber(pt.x) || !readNumber(pt.y))
            return false;
        // Skip optional Z / M coordinates if present before ',' or ')'.
        skipWhitespace();
        while (pos_ < src_.size() && peek() != QLatin1Char(',') && peek() != QLatin1Char(')')) {
            double extra = 0.0;
            if (!readNumber(extra))
                return false;
            skipWhitespace();
        }
        return true;
    }

    bool readPointSequence(QVector<GeoPoint> &pts) {
        if (!expectChar(QLatin1Char('(')))
            return false;
        pts.clear();
        while (true) {
            GeoPoint pt;
            if (!readPoint(pt))
                return false;
            pts.append(pt);
            if (expectChar(QLatin1Char(',')))
                continue;
            break;
        }
        return expectChar(QLatin1Char(')')) && !pts.isEmpty();
    }

    bool readPolygonRings(QVector<QVector<GeoPoint>> &shapes) {
        if (!expectChar(QLatin1Char('(')))
            return false;
        while (true) {
            QVector<GeoPoint> ring;
            if (!readPointSequence(ring) || ring.size() < 3) {
                error_ = trText(QStringLiteral("POLYGON 每个环至少需要 3 个坐标点"));
                return false;
            }
            shapes.append(ring);
            if (expectChar(QLatin1Char(',')))
                continue;
            break;
        }
        return expectChar(QLatin1Char(')'));
    }

    bool readMultiPoint(QVector<QVector<GeoPoint>> &shapes) {
        if (!expectChar(QLatin1Char('(')))
            return false;
        while (true) {
            skipWhitespace();
            GeoPoint pt;
            if (peek() == QLatin1Char('(')) {
                if (!expectChar(QLatin1Char('(')) || !readPoint(pt) || !expectChar(QLatin1Char(')')))
                    return false;
            } else {
                if (!readPoint(pt))
                    return false;
            }
            shapes.append({pt});
            if (expectChar(QLatin1Char(',')))
                continue;
            break;
        }
        return expectChar(QLatin1Char(')')) && !shapes.isEmpty();
    }

    bool readMultiLineString(QVector<QVector<GeoPoint>> &shapes) {
        if (!expectChar(QLatin1Char('(')))
            return false;
        while (true) {
            QVector<GeoPoint> line;
            if (!readPointSequence(line) || line.size() < 2)
                return false;
            shapes.append(line);
            if (expectChar(QLatin1Char(',')))
                continue;
            break;
        }
        return expectChar(QLatin1Char(')')) && !shapes.isEmpty();
    }

    bool readMultiPolygon(QVector<QVector<GeoPoint>> &shapes) {
        if (!expectChar(QLatin1Char('(')))
            return false;
        while (true) {
            if (!readPolygonRings(shapes))
                return false;
            if (expectChar(QLatin1Char(',')))
                continue;
            break;
        }
        return expectChar(QLatin1Char(')')) && !shapes.isEmpty();
    }

    QString src_;
    int pos_ = 0;
    QString error_;
};

} // namespace

MysqlDdlLockImpact analyzeMysqlDdlLockImpact(const QString &alterSql,
                                             int mysqlMajor,
                                             int mysqlMinor,
                                             int mysqlPatch) {
    MysqlDdlLockImpact out;
    const QString cleaned = stripSqlComments(alterSql).trimmed();
    if (cleaned.isEmpty()) {
        out.summary = trText(QStringLiteral("请输入 ALTER TABLE 语句进行无锁 DDL 预判"));
        out.detail = trText(QStringLiteral("支持分析 ADD/DROP/MODIFY/CHANGE/RENAME COLUMN、索引、主键、生成列与字符集变更。"));
        return out;
    }

    // Strip trailing semicolon for parsing.
    QString stmt = cleaned;
    while (stmt.endsWith(QLatin1Char(';')))
        stmt.chop(1);
    stmt = stmt.trimmed();

    static const QRegularExpression alterHeaderRe(
        QStringLiteral(R"(^ALTER\s+(?:IGNORE\s+)?TABLE\s+(?:`[^`]+`|\"[^\"]+\"|[^\s(]+)(?:\s*\.\s*(?:`[^`]+`|\"[^\"]+\"|[^\s(]+))?\s+(.+)$)"),
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::DotMatchesEverythingOption);
    const QRegularExpressionMatch headerMatch = alterHeaderRe.match(stmt);
    if (!headerMatch.hasMatch()) {
        out.algorithm = MysqlDdlAlgorithm::Unknown;
        out.lockLevel = MysqlDdlLockLevel::Default;
        out.summary = trText(QStringLiteral("仅支持分析标准 ALTER TABLE DDL 语句"));
        out.detail = trText(QStringLiteral("请确认语句以 ALTER TABLE <table_name> 开头，并包含至少一个变更子句。"));
        out.suggestedSql = alterSql.trimmed();
        return out;
    }

    const QString body = headerMatch.captured(1).trimmed();
    const QStringList clauses = splitTopLevelCommaClauses(body);
    if (clauses.isEmpty()) {
        out.summary = trText(QStringLiteral("未检测到有效 ALTER 子句"));
        return out;
    }

    bool initialized = false;
    QStringList summaries;
    QStringList details;
    for (const QString &clause : clauses) {
        bool modifierOnly = false;
        const MysqlDdlLockImpact part = analyzeSingleAlterClause(clause, mysqlMajor, mysqlMinor, mysqlPatch, modifierOnly);
        if (modifierOnly)
            continue;
        if (!initialized) {
            out = part;
            initialized = true;
        } else {
            if (algorithmSeverity(part.algorithm) > algorithmSeverity(out.algorithm))
                out.algorithm = part.algorithm;
            if (lockSeverity(part.lockLevel) > lockSeverity(out.lockLevel))
                out.lockLevel = part.lockLevel;
            out.triggersFullTableCopy = out.triggersFullTableCopy || part.triggersFullTableCopy;
            out.blocksDml = out.blocksDml || part.blocksDml;
        }
        if (!part.summary.isEmpty())
            summaries << part.summary;
        if (!part.detail.isEmpty())
            details << part.detail;
    }

    if (!initialized) {
        out.algorithm = MysqlDdlAlgorithm::Unknown;
        out.lockLevel = MysqlDdlLockLevel::Default;
        out.summary = trText(QStringLiteral("仅包含 ALGORITHM/LOCK 执行选项，缺少实际表结构变更"));
        out.suggestedSql = stmt + QLatin1Char(';');
        return out;
    }

    if (summaries.size() > 1) {
        out.summary = summaries.join(QStringLiteral("；"));
        out.detail = details.join(QStringLiteral("\n"));
    }
    out.suggestedSql = normalizeSuggestedAlterSql(stmt, out.algorithm, out.lockLevel);
    return out;
}

QString buildPgVectorIndexSql(const QString &schema,
                                const QString &table,
                                const QString &column,
                                PgVectorIndexKind kind,
                                PgVectorMetric metric,
                                int m,
                                int efConstruction,
                                int lists) {
    const QString qualified = quotePgQualified(schema, table);
    const QString cleanCol = column.trimmed().isEmpty() ? QStringLiteral("embedding") : column.trimmed();
    const QString qCol = quoteIdentifier(cleanCol, DatabaseKind::PostgreSQL);

    QString opClass = QStringLiteral("vector_l2_ops");
    switch (metric) {
    case PgVectorMetric::L2: opClass = QStringLiteral("vector_l2_ops"); break;
    case PgVectorMetric::Cosine: opClass = QStringLiteral("vector_cosine_ops"); break;
    case PgVectorMetric::InnerProduct: opClass = QStringLiteral("vector_ip_ops"); break;
    }

    if (kind == PgVectorIndexKind::Hnsw) {
        const QString idxName = makeSafeIndexIdent(QStringLiteral("idx_hnsw"), table, cleanCol);
        const int safeM = std::clamp(m, 2, 128);
        const int safeEf = std::clamp(efConstruction, 4, 2000);
        return QStringLiteral(
                   "CREATE INDEX IF NOT EXISTS %1\n"
                   "  ON %2 USING hnsw (%3 %4)\n"
                   "  WITH (m = %5, ef_construction = %6);")
            .arg(idxName, qualified, qCol, opClass)
            .arg(safeM)
            .arg(safeEf);
    }

    const QString idxName = makeSafeIndexIdent(QStringLiteral("idx_ivfflat"), table, cleanCol);
    const int safeLists = std::max(1, lists);
    return QStringLiteral(
               "CREATE INDEX IF NOT EXISTS %1\n"
               "  ON %2 USING ivfflat (%3 %4)\n"
               "  WITH (lists = %5);")
        .arg(idxName, qualified, qCol, opClass)
        .arg(safeLists);
}

QString buildPgVectorTopKQuerySql(const QString &schema,
                                    const QString &table,
                                    const QString &column,
                                    const QString &selectCols,
                                    const QString &vectorLiteral,
                                    PgVectorMetric metric,
                                    int topK) {
    const QString qualified = quotePgQualified(schema, table);
    const QString cleanCol = column.trimmed().isEmpty() ? QStringLiteral("embedding") : column.trimmed();
    const QString qCol = quoteIdentifier(cleanCol, DatabaseKind::PostgreSQL);
    const QString cols = selectCols.trimmed().isEmpty() ? QStringLiteral("*") : selectCols.trimmed();
    QString vec = vectorLiteral.trimmed();
    if (vec.isEmpty())
        vec = QStringLiteral("[0.1, 0.2, 0.3]");
    if (vec.size() >= 2 && vec.startsWith(QLatin1Char('\'')) && vec.endsWith(QLatin1Char('\'')))
        vec = vec.mid(1, vec.size() - 2);
    const QString safeVec = escapeSqlStringLiteral(vec);

    QString op = QStringLiteral("<->");
    switch (metric) {
    case PgVectorMetric::L2: op = QStringLiteral("<->"); break;
    case PgVectorMetric::Cosine: op = QStringLiteral("<=>"); break;
    case PgVectorMetric::InnerProduct: op = QStringLiteral("<#>"); break;
    }

    const int safeLimit = std::max(1, topK);
    return QStringLiteral(
               "SELECT %1,\n"
               "       (%2 %3 '%4'::vector) AS distance\n"
               "FROM %5\n"
               "ORDER BY %2 %3 '%4'::vector\n"
               "LIMIT %6;")
        .arg(cols, qCol, op, safeVec, qualified)
        .arg(safeLimit);
}

ParsedWktGeometry parseWktGeometry(const QString &wkt) {
    WktParser parser(wkt);
    return parser.parse();
}

QString buildPostGisProximityQuerySql(const QString &schema,
                                       const QString &table,
                                       const QString &geomCol,
                                       double lon,
                                       double lat,
                                       int srid,
                                       int limit) {
    const QString qualified = quotePgQualified(schema, table);
    const QString qGeom = quoteIdentifier(geomCol.trimmed().isEmpty() ? QStringLiteral("geom") : geomCol.trimmed(),
                                          DatabaseKind::PostgreSQL);
    const int safeSrid = srid > 0 ? srid : 4326;
    const int safeLimit = std::max(1, limit);
    const QString lonText = QString::number(lon, 'f', 6);
    const QString latText = QString::number(lat, 'f', 6);
    const QString targetPoint = QStringLiteral("ST_SetSRID(ST_MakePoint(%1, %2), %3)")
                                    .arg(lonText, latText)
                                    .arg(safeSrid);

    if (safeSrid == 4326) {
        return QStringLiteral(
                   "SELECT *,\n"
                   "       ST_Distance(%1::geography, %2::geography) AS distance_m\n"
                   "FROM %3\n"
                   "ORDER BY %1 <-> %2\n"
                   "LIMIT %4;")
            .arg(qGeom, targetPoint, qualified)
            .arg(safeLimit);
    }

    return QStringLiteral(
               "SELECT *,\n"
               "       ST_Distance(%1, %2) AS distance\n"
               "FROM %3\n"
               "ORDER BY %1 <-> %2\n"
               "LIMIT %4;")
        .arg(qGeom, targetPoint, qualified)
        .arg(safeLimit);
}

QString buildPgJsonbGinIndexSql(const QString &schema,
                                  const QString &table,
                                  const QString &column,
                                  bool jsonbPathOps) {
    const QString qualified = quotePgQualified(schema, table);
    const QString cleanCol = column.trimmed().isEmpty() ? QStringLiteral("payload") : column.trimmed();
    const QString qCol = quoteIdentifier(cleanCol, DatabaseKind::PostgreSQL);
    const QString idxName = makeSafeIndexIdent(QStringLiteral("idx_gin"), table, cleanCol);
    const QString opClass = jsonbPathOps ? QStringLiteral(" jsonb_path_ops") : QString();
    return QStringLiteral(
               "CREATE INDEX IF NOT EXISTS %1\n"
               "  ON %2 USING gin (%3%4);")
        .arg(idxName, qualified, qCol, opClass);
}

QString buildPgTsvectorFtsSql(const QString &schema,
                                const QString &table,
                                const QString &textCol,
                                const QString &langConfig,
                                const QString &queryText) {
    const QString qualified = quotePgQualified(schema, table);
    const QString cleanCol = textCol.trimmed().isEmpty() ? QStringLiteral("content") : textCol.trimmed();
    const QString qCol = quoteIdentifier(cleanCol, DatabaseKind::PostgreSQL);
    const QString idxName = makeSafeIndexIdent(QStringLiteral("idx_fts"), table, cleanCol);
    const QString safeLang = escapeSqlStringLiteral(langConfig.trimmed().isEmpty() ? QStringLiteral("simple") : langConfig.trimmed());
    const QString safeQuery = escapeSqlStringLiteral(queryText.trimmed().isEmpty() ? QStringLiteral("database search") : queryText.trimmed());
    const QString tsvExpr = QStringLiteral("to_tsvector('%1', COALESCE(%2, ''))").arg(safeLang, qCol);

    return QStringLiteral(
               "CREATE INDEX IF NOT EXISTS %1\n"
               "  ON %2 USING gin (%3);\n\n"
               "SELECT *,\n"
               "       ts_rank(%3, websearch_to_tsquery('%4', '%5')) AS rank\n"
               "FROM %2\n"
               "WHERE %3 @@ websearch_to_tsquery('%4', '%5')\n"
               "ORDER BY rank DESC\n"
               "LIMIT 50;")
        .arg(idxName, qualified, tsvExpr, safeLang, safeQuery);
}

QString buildTimescaleCompressionPolicySql(const QString &schema,
                                             const QString &hypertable,
                                             const QString &segmentBy,
                                             const QString &orderBy,
                                             const QString &compressAfter,
                                             const QString &dropAfter) {
    const QString qualified = quotePgQualified(schema, hypertable);
    QStringList setClauses;
    setClauses << QStringLiteral("timescaledb.compress");
    if (!segmentBy.trimmed().isEmpty()) {
        setClauses << QStringLiteral("timescaledb.compress_segmentby = '%1'")
                          .arg(escapeSqlStringLiteral(segmentBy.trimmed()));
    }
    if (!orderBy.trimmed().isEmpty()) {
        setClauses << QStringLiteral("timescaledb.compress_orderby = '%1'")
                          .arg(escapeSqlStringLiteral(orderBy.trimmed()));
    }

    const QString safeCompress = escapeSqlStringLiteral(
        compressAfter.trimmed().isEmpty() ? QStringLiteral("7 days") : compressAfter.trimmed());
    const QString safeQualifiedLit = escapeSqlStringLiteral(qualified);

    QString sql = QStringLiteral(
                      "ALTER TABLE %1 SET (\n  %2\n);\n\n"
                      "SELECT add_compression_policy('%3', INTERVAL '%4');")
                      .arg(qualified, setClauses.join(QStringLiteral(",\n  ")), safeQualifiedLit, safeCompress);

    if (!dropAfter.trimmed().isEmpty()) {
        sql += QStringLiteral("\nSELECT add_retention_policy('%1', INTERVAL '%2');")
                   .arg(safeQualifiedLit, escapeSqlStringLiteral(dropAfter.trimmed()));
    }
    return sql;
}

QString buildMaterializedViewDiagnosticSql(DatabaseKind kind,
                                           const QString &schema,
                                           const QString &viewName) {
    const QString cleanSchema = schema.trimmed();
    const QString cleanView = viewName.trimmed();

    if (usesOracleSql(kind)) {
        const QString schemaFilter = cleanSchema.isEmpty()
            ? QStringLiteral("USER")
            : QStringLiteral("'%1'").arg(escapeSqlStringLiteral(cleanSchema.toUpper()));
        QString sql = QStringLiteral(
                          "SELECT m.owner,\n"
                          "       m.mview_name,\n"
                          "       m.refresh_mode,\n"
                          "       m.refresh_method,\n"
                          "       m.rewrite_enabled,\n"
                          "       m.staleness,\n"
                          "       m.last_refresh_type,\n"
                          "       m.last_refresh_date\n"
                          "FROM all_mviews m\n"
                          "WHERE m.owner = %1")
                          .arg(schemaFilter);
        if (!cleanView.isEmpty()) {
            sql += QStringLiteral("\n  AND m.mview_name = '%1'")
                       .arg(escapeSqlStringLiteral(cleanView.toUpper()));
        }
        sql += QStringLiteral("\nORDER BY m.mview_name;");
        return sql;
    }

    if (kind == DatabaseKind::Dameng) {
        const QString schemaFilter = cleanSchema.isEmpty()
            ? QStringLiteral("SYS_CONTEXT('USERENV', 'CURRENT_SCHEMA')")
            : QStringLiteral("'%1'").arg(escapeSqlStringLiteral(cleanSchema.toUpper()));
        QString sql = QStringLiteral(
                          "SELECT o.owner,\n"
                          "       o.object_name AS mview_name,\n"
                          "       o.status,\n"
                          "       o.last_ddl_time\n"
                          "FROM sys.all_objects o\n"
                          "JOIN sys.vsysobjects s ON s.id = o.object_id\n"
                          "WHERE o.owner = %1\n"
                          "  AND o.object_type = 'VIEW'\n"
                          "  AND BITAND(s.info1, 512) > 0")
                          .arg(schemaFilter);
        if (!cleanView.isEmpty()) {
            sql += QStringLiteral("\n  AND o.object_name = '%1'")
                       .arg(escapeSqlStringLiteral(cleanView.toUpper()));
        }
        sql += QStringLiteral("\nORDER BY o.object_name;");
        return sql;
    }

    // PostgreSQL & PG-compatible dialects
    const QString schemaExpr = cleanSchema.isEmpty()
        ? QStringLiteral("current_schema()")
        : QStringLiteral("'%1'").arg(escapeSqlStringLiteral(cleanSchema));
    QString sql = QStringLiteral(
                      "SELECT m.schemaname,\n"
                      "       m.matviewname,\n"
                      "       m.ispopulated,\n"
                      "       m.hasindexes,\n"
                      "       pg_catalog.pg_total_relation_size(c.oid) AS total_bytes,\n"
                      "       m.definition\n"
                      "FROM pg_catalog.pg_matviews m\n"
                      "JOIN pg_catalog.pg_namespace n ON n.nspname = m.schemaname\n"
                      "JOIN pg_catalog.pg_class c ON c.relnamespace = n.oid\n"
                      "  AND c.relname = m.matviewname AND c.relkind = 'm'\n"
                      "WHERE m.schemaname = %1")
                      .arg(schemaExpr);
    if (!cleanView.isEmpty()) {
        sql += QStringLiteral("\n  AND m.matviewname = '%1'")
                   .arg(escapeSqlStringLiteral(cleanView));
    }
    sql += QStringLiteral("\nORDER BY m.matviewname;");
    return sql;
}

QString buildOracleMvLogSql(const QString &schema,
                            const QString &baseTable,
                            bool withRowId,
                            bool includingNewValues) {
    const QString qualified = quoteOracleQualified(schema, baseTable);
    QStringList withParts;
    withParts << (withRowId ? QStringLiteral("ROWID") : QStringLiteral("PRIMARY KEY"));
    withParts << QStringLiteral("SEQUENCE");
    QString sql = QStringLiteral("CREATE MATERIALIZED VIEW LOG ON %1\n  WITH %2")
                      .arg(qualified, withParts.join(QStringLiteral(", ")));
    if (includingNewValues)
        sql += QStringLiteral("\n  INCLUDING NEW VALUES");
    sql += QLatin1Char(';');
    return sql;
}

QString buildOracleMvFastRefreshSql(const QString &schema,
                                    const QString &mvName,
                                    bool enableQueryRewrite) {
    const QString qualified = quoteOracleQualified(schema, mvName);
    const QString rewriteClause = enableQueryRewrite
        ? QStringLiteral("ENABLE QUERY REWRITE")
        : QStringLiteral("DISABLE QUERY REWRITE");
    const QString safeNameLit = escapeSqlStringLiteral(
        schema.trimmed().isEmpty()
            ? mvName.trimmed()
            : QStringLiteral("%1.%2").arg(schema.trimmed(), mvName.trimmed()));

    return QStringLiteral(
               "ALTER MATERIALIZED VIEW %1\n"
               "  REFRESH FAST ON DEMAND\n"
               "  %2;\n\n"
               "BEGIN\n"
               "  DBMS_MVIEW.REFRESH(list => '%3', method => 'F', atomic_refresh => FALSE);\n"
               "END;")
        .arg(qualified, rewriteClause, safeNameLit);
}

QString buildOracle23VectorIndexSql(const QString &schema,
                                      const QString &table,
                                      const QString &column,
                                      int targetAccuracy) {
    const QString qualified = quoteOracleQualified(schema, table);
    const QString cleanCol = column.trimmed().isEmpty() ? QStringLiteral("EMBEDDING") : column.trimmed();
    const QString qCol = quoteIdentifier(cleanCol, DatabaseKind::Oracle);
    const QString idxName = makeSafeOracleIndexIdent(QStringLiteral("IDX_VEC"), table, cleanCol);
    const int safeAccuracy = std::clamp(targetAccuracy, 1, 100);

    return QStringLiteral(
               "CREATE VECTOR INDEX %1 ON %2 (%3)\n"
               "  ORGANIZATION INMEMORY NEIGHBOR GRAPH\n"
               "  DISTANCE COSINE\n"
               "  WITH TARGET ACCURACY %4;")
        .arg(idxName, qualified, qCol)
        .arg(safeAccuracy);
}

QString buildOracle23JsonDualityViewSql(const QString &schema,
                                         const QString &viewName,
                                         const QString &rootTable,
                                         const QString &rootAlias) {
    const QString qView = quoteOracleQualified(schema, viewName);
    const QString qRoot = quoteOracleQualified(schema, rootTable);
    const QString alias = rootAlias.trimmed().isEmpty() ? QStringLiteral("t") : rootAlias.trimmed();
    const QString qAlias = quoteIdentifier(alias, DatabaseKind::Oracle);

    return QStringLiteral(
               "CREATE OR REPLACE JSON RELATIONAL DUALITY VIEW %1 AS\n"
               "SELECT JSON {\n"
               "  '_id' : %2.id\n"
               "}\n"
               "FROM %3 %2 WITH INSERT UPDATE DELETE;")
        .arg(qView, qAlias, qRoot);
}

QString buildOracle23PropertyGraphSql(const QString &schema,
                                       const QString &graphName,
                                       const QString &vertexTable,
                                       const QString &edgeTable) {
    const QString qGraph = quoteOracleQualified(schema, graphName);
    const QString qVertex = quoteOracleQualified(schema, vertexTable);
    const QString qEdge = quoteOracleQualified(schema, edgeTable);

    return QStringLiteral(
               "CREATE PROPERTY GRAPH %1\n"
               "  VERTEX TABLES (\n"
               "    %2 KEY (id)\n"
               "  )\n"
               "  EDGE TABLES (\n"
               "    %3 KEY (id)\n"
               "      SOURCE KEY (src_id) REFERENCES %2 (id)\n"
               "      DESTINATION KEY (dst_id) REFERENCES %2 (id)\n"
               "  );\n\n"
               "SELECT *\n"
               "FROM GRAPH_TABLE (%1\n"
               "  MATCH (src)-[e]->(dst)\n"
               "  COLUMNS (src.id AS src_id, dst.id AS dst_id)\n"
               ")\n"
               "FETCH FIRST 50 ROWS ONLY;")
        .arg(qGraph, qVertex, qEdge);
}

} // namespace quesail
