#include "quesail/table_copy_diagnostics.hpp"

#include "quesail/database.hpp"
#include "quesail/i18n.hpp"
#include "quesail/sql.hpp"

namespace quesail {

namespace {

QString tableObjectKindLabel(TableObjectKind kind) {
    switch (kind) {
    case TableObjectKind::Index:
        return quesail::trText(QStringLiteral("索引"));
    case TableObjectKind::ForeignKey:
        return quesail::trText(QStringLiteral("外键"));
    case TableObjectKind::Check:
        return quesail::trText(QStringLiteral("检查约束"));
    case TableObjectKind::Trigger:
        return quesail::trText(QStringLiteral("触发器"));
    }
    return quesail::trText(QStringLiteral("对象"));
}

QString unquoteIdentifier(const QString &raw, bool &quoted) {
    if (raw.size() >= 2 && raw.startsWith(QLatin1Char('"')) && raw.endsWith(QLatin1Char('"'))) {
        quoted = true;
        QString inner = raw.mid(1, raw.size() - 2);
        inner.replace(QStringLiteral("\"\""), QStringLiteral("\""));
        return inner;
    }
    quoted = false;
    return raw;
}

bool matchesColumnName(const QString &rawToken, const QString &columnName) {
    bool quoted = false;
    const QString name = unquoteIdentifier(rawToken, quoted);
    return quoted ? (name == columnName) : (name.compare(columnName, Qt::CaseInsensitive) == 0);
}

bool isSignToken(const QString &text) {
    return text == QLatin1String("+") || text == QLatin1String("-");
}

} // namespace

bool isCopyableDamengIdentityColumn(DatabaseKind driver, const TableColumn &column) {
    return driver == DatabaseKind::Dameng && column.autoIncrement &&
           column.generation.isEmpty() && column.generatedExpression.isEmpty() &&
           (column.protectedReason.isEmpty() ||
            column.protectedReason == QStringLiteral("已有标识或生成字段请通过 SQL 编辑"));
}

bool hasCopyableDamengIdentityColumn(DatabaseKind driver, const TableDefinition &schema) {
    if (driver != DatabaseKind::Dameng)
        return false;
    for (const auto &column : schema.columns) {
        if (isCopyableDamengIdentityColumn(driver, column))
            return true;
    }
    return false;
}

DamengIdentityInsertGuard enableDamengIdentityInsert(
    Database &db, const ConnectionProfile &profile, const CatalogNode &destination,
    const TableDefinition &schema, const std::function<void(const QString &)> &exec) {
    if (!hasCopyableDamengIdentityColumn(profile.driver, schema))
        return {};
    const QString qualified = tableQualifiedName(profile, destination);
    exec(QStringLiteral("SET IDENTITY_INSERT ") + qualified + QStringLiteral(" ON"));
    return {[&db, qualified] {
        try {
            const auto off = db.execute(QStringLiteral("SET IDENTITY_INSERT ") + qualified + QStringLiteral(" OFF"),
                                        {}, cancellation());
            (void)off;
        } catch (...) {
        }
    }};
}

QString extractDamengIdentityClause(const QString &rawSql, const QString &columnName) {
    if (rawSql.trimmed().isEmpty() || columnName.trimmed().isEmpty())
        return {};
    const QByteArray utf8 = rawSql.toUtf8();
    const auto lexed = sql::lex(std::string_view(utf8.constData(), std::size_t(utf8.size())),
                                sql::Dialect::Oracle);
    if (!lexed.diagnostics.empty())
        return {};
    struct Tok {
        sql::TokenKind kind;
        QString text;
    };
    QVector<Tok> toks;
    toks.reserve(int(lexed.tokens.size()));
    for (const auto &t : lexed.tokens) {
        if (t.kind == sql::TokenKind::Comment)
            continue;
        toks.push_back({t.kind, QString::fromUtf8(utf8.constData() + t.begin, qsizetype(t.end - t.begin))});
    }
    int openIdx = -1;
    for (int i = 0; i < toks.size(); ++i) {
        if (toks[i].kind == sql::TokenKind::Symbol && toks[i].text == QLatin1String("(")) {
            openIdx = i;
            break;
        }
    }
    if (openIdx < 0)
        return {};
    int depth = 1;
    int itemStart = openIdx + 1;
    auto checkItem = [&](int start, int end) -> QString {
        if (start >= end)
            return {};
        const auto &first = toks[start];
        if (first.kind != sql::TokenKind::Word && first.kind != sql::TokenKind::Identifier)
            return {};
        if (!matchesColumnName(first.text, columnName))
            return {};
        int innerDepth = 0;
        for (int i = start + 1; i < end; ++i) {
            if (toks[i].kind == sql::TokenKind::Symbol) {
                if (toks[i].text == QLatin1String("(")) ++innerDepth;
                else if (toks[i].text == QLatin1String(")") && innerDepth > 0) --innerDepth;
                continue;
            }
            if (innerDepth != 0 || toks[i].kind != sql::TokenKind::Word ||
                toks[i].text.compare(QLatin1String("IDENTITY"), Qt::CaseInsensitive) != 0)
                continue;
            int p = i + 1;
            if (p >= end || toks[p].kind != sql::TokenKind::Symbol || toks[p].text != QLatin1String("("))
                return {};
            ++p;
            auto readSignedInt = [&]() -> QString {
                QString out;
                if (p < end && toks[p].kind == sql::TokenKind::Symbol && isSignToken(toks[p].text)) {
                    out += toks[p].text;
                    ++p;
                }
                if (p >= end || toks[p].kind != sql::TokenKind::Number)
                    return {};
                for (const QChar ch : toks[p].text) {
                    if (!ch.isDigit())
                        return {};
                }
                out += toks[p].text;
                ++p;
                return out;
            };
            const QString seed = readSignedInt();
            if (seed.isEmpty() || p >= end || toks[p].kind != sql::TokenKind::Symbol ||
                toks[p].text != QLatin1String(","))
                return {};
            ++p;
            const QString inc = readSignedInt();
            if (inc.isEmpty() || p >= end || toks[p].kind != sql::TokenKind::Symbol ||
                toks[p].text != QLatin1String(")"))
                return {};
            return QStringLiteral("IDENTITY(%1, %2)").arg(seed, inc);
        }
        return {};
    };
    for (int i = openIdx + 1; i < toks.size(); ++i) {
        if (toks[i].kind == sql::TokenKind::Symbol) {
            if (toks[i].text == QLatin1String("(")) {
                ++depth;
            } else if (toks[i].text == QLatin1String(")")) {
                --depth;
                if (depth == 0)
                    return checkItem(itemStart, i);
            } else if (toks[i].text == QLatin1String(",") && depth == 1) {
                if (const QString found = checkItem(itemStart, i); !found.isEmpty())
                    return found;
                itemStart = i + 1;
            }
        }
    }
    return {};
}

void prepareDamengCopyDefinition(TableDefinition &base) {
    if (base.rawSql.trimmed().isEmpty())
        return;
    for (auto &column : base.columns) {
        if (!column.autoIncrement || !column.attributes.isEmpty())
            continue;
        if (const QString clause = extractDamengIdentityClause(base.rawSql, column.name); !clause.isEmpty())
            column.attributes = clause;
    }
}

QStringList explainCatalogTableCopyBlockers(DatabaseKind driver, const TableDefinition &base) {
    QStringList reasons;
    if (base.columns.isEmpty())
        reasons << quesail::trText(QStringLiteral("未读取到表字段定义"));
    if (driver == DatabaseKind::YashanDb && base.engine != QLatin1String("HEAP")) {
        const QString engine = base.engine.isEmpty() ? quesail::trText(QStringLiteral("未知")) : base.engine;
        reasons << quesail::trText(QStringLiteral("YashanDB 仅支持复制 HEAP 存储引擎的表（当前引擎：%1）"))
                       .arg(engine);
    }
    if (base.node.tableProperties.value(QStringLiteral("partitionedTable")).toBool())
        reasons << quesail::trText(QStringLiteral("此表为分区表"));
    if (base.node.tableProperties.value(QStringLiteral("db2SpecialTable")).toBool())
        reasons << quesail::trText(QStringLiteral("此表包含 Db2 特殊表结构"));
    for (const auto &column : base.columns) {
        if (isCopyableDamengIdentityColumn(driver, column))
            continue;
        if (!column.protectedReason.isEmpty()) {
            reasons << quesail::trText(QStringLiteral("字段 %1：%2"))
                           .arg(column.name, column.protectedReason);
        }
        if ((driver == DatabaseKind::Dameng || driver == DatabaseKind::Db2) && column.autoIncrement) {
            reasons << quesail::trText(QStringLiteral("字段 %1 使用自增（IDENTITY）定义"))
                           .arg(column.name);
        }
    }
    for (const auto &object : base.objects) {
        if (object.kind == TableObjectKind::Trigger) {
            reasons << quesail::trText(QStringLiteral("触发器 %1（复制表不自动迁移触发器）"))
                           .arg(object.name);
        } else if (!object.protectedReason.isEmpty()) {
            reasons << quesail::trText(QStringLiteral("%1 %2：%3"))
                           .arg(tableObjectKindLabel(object.kind), object.name, object.protectedReason);
        }
    }
    return reasons;
}

QString formatCatalogTableCopyBlockerError(DatabaseKind driver, const TableDefinition &base,
                                           bool db2DumpHint) {
    const QStringList reasons = explainCatalogTableCopyBlockers(driver, base);
    if (reasons.isEmpty())
        return {};
    constexpr int kMaxListedReasons = 12;
    QStringList bullets;
    const int shown = qMin(reasons.size(), kMaxListedReasons);
    bullets.reserve(shown + 1);
    for (int i = 0; i < shown; ++i)
        bullets << QStringLiteral("• ") + reasons.at(i);
    if (reasons.size() > kMaxListedReasons) {
        bullets << quesail::trText(QStringLiteral("• 其余 %1 项未展开"))
                       .arg(reasons.size() - kMaxListedReasons);
    }
    const QString headline = db2DumpHint
        ? quesail::trText(QStringLiteral("此 Db2 表包含特殊结构，完整定义请使用 Schema 原生 SQL 转储。"))
        : quesail::trText(QStringLiteral("此表含有需要单独迁移的结构，请先导出原生 DDL。"));
    return quesail::trText(QStringLiteral("%1\n具体原因：\n%2"))
        .arg(headline, bullets.join(QLatin1Char('\n')));
}

} // namespace quesail
