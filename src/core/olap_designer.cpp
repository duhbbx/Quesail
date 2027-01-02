#include "quesail/olap_designer.hpp"
#include "quesail/olap_external_catalog.hpp"
#include "quesail/i18n.hpp"

#include "quesail/catalog.hpp"
#include "quesail/sql.hpp"

#include <QRegularExpression>
#include <QSet>
#include <algorithm>

namespace quesail {
namespace {

bool hasControlCharacters(const QString &value, bool allowWhitespaceControls) {
    for (const QChar ch : value) {
        if (ch == QChar::Null)
            return true;
        if (ch.category() == QChar::Other_Control) {
            if (allowWhitespaceControls &&
                (ch == QLatin1Char('\n') || ch == QLatin1Char('\r') || ch == QLatin1Char('\t')))
                continue;
            return true;
        }
    }
    return false;
}

bool validateIdentifier(const QString &name,
                        const QString &label,
                        bool required,
                        QStringList &errors) {
    const QString trimmed = name.trimmed();
    if (trimmed.isEmpty()) {
        if (required)
            errors << quesail::trText(QStringLiteral("%1不能为空。")).arg(label);
        return !required;
    }
    if (hasControlCharacters(name, false)) {
        errors << quesail::trText(QStringLiteral("%1不能包含空字符或控制字符。")).arg(label);
        return false;
    }
    if (trimmed.toUtf8().size() > 256) {
        errors << quesail::trText(QStringLiteral("%1长度不能超过 256 字节。")).arg(label);
        return false;
    }
    return true;
}

QString quoteOlapIdentifier(const QString &name, DatabaseKind kind) {
    return quoteIdentifier(name.trimmed(), kind);
}

QString formatQualifiedTableName(const QString &database,
                                 const QString &tableName,
                                 DatabaseKind kind) {
    const QString db = database.trimmed();
    const QString tbl = quoteOlapIdentifier(tableName, kind);
    return db.isEmpty() ? tbl : quoteOlapIdentifier(db, kind) + QLatin1Char('.') + tbl;
}

QString clickHouseStringLiteral(QString value) {
    value.replace(QLatin1Char('\\'), QStringLiteral("\\\\"))
        .replace(QLatin1Char('\''), QStringLiteral("\\'"))
        .replace(QLatin1Char('\n'), QStringLiteral("\\n"))
        .replace(QLatin1Char('\r'), QStringLiteral("\\r"))
        .replace(QChar::Null, QStringLiteral("\\0"));
    return QLatin1Char('\'') + value + QLatin1Char('\'');
}

QString dorisStringLiteral(QString value) {
    value.replace(QLatin1Char('\\'), QStringLiteral("\\\\"))
        .replace(QLatin1Char('\''), QStringLiteral("''"));
    return QLatin1Char('\'') + value + QLatin1Char('\'');
}

QString dorisDoubleQuotedProperty(QString value) {
    value.replace(QLatin1Char('\\'), QStringLiteral("\\\\"))
        .replace(QLatin1Char('"'), QStringLiteral("\\\""));
    return QLatin1Char('"') + value + QLatin1Char('"');
}

bool validateSqlExpression(const QString &expr,
                           const QString &label,
                           bool allowTopLevelComma,
                           QStringList &errors) {
    const QString trimmed = expr.trimmed();
    if (trimmed.isEmpty())
        return true;
    if (hasControlCharacters(expr, true)) {
        errors << quesail::trText(QStringLiteral("%1不能包含空字符或非法控制字符。")).arg(label);
        return false;
    }
    const QByteArray bytes = trimmed.toUtf8();
    const auto lexed = sql::lex(std::string_view(bytes.constData(), static_cast<size_t>(bytes.size())),
                                sql::Dialect::MySQL);
    if (!lexed.diagnostics.empty()) {
        errors << quesail::trText(QStringLiteral("%1存在未闭合的引号或注释。")).arg(label);
        return false;
    }
    if (lexed.tokens.empty()) {
        errors << quesail::trText(QStringLiteral("%1不能为空。")).arg(label);
        return false;
    }

    static const QSet<QString> forbiddenTopLevelKeywords{
        QStringLiteral("DROP"),     QStringLiteral("ALTER"),    QStringLiteral("CREATE"),
        QStringLiteral("TRUNCATE"), QStringLiteral("INSERT"),   QStringLiteral("UPDATE"),
        QStringLiteral("GRANT"),    QStringLiteral("REVOKE"),   QStringLiteral("ATTACH"),
        QStringLiteral("DETACH"),   QStringLiteral("SYSTEM"),   QStringLiteral("KILL"),
        QStringLiteral("SELECT"),   QStringLiteral("UNION"),    QStringLiteral("RENAME"),
        QStringLiteral("REPLACE")};

    int parenDepth = 0;
    int bracketDepth = 0;
    for (const auto &token : lexed.tokens) {
        const QString text =
            QString::fromUtf8(bytes.mid(static_cast<int>(token.begin), static_cast<int>(token.end - token.begin)));
        if (token.kind == sql::TokenKind::Comment) {
            errors << quesail::trText(QStringLiteral("%1不能包含 SQL 注释。")).arg(label);
            return false;
        }
        if (token.kind == sql::TokenKind::Symbol) {
            if (text == QLatin1String(";")) {
                errors << quesail::trText(QStringLiteral("%1不能包含分号或多语句。")).arg(label);
                return false;
            }
            if (text == QLatin1String("(")) {
                ++parenDepth;
            } else if (text == QLatin1String("[")) {
                ++bracketDepth;
            } else if (text == QLatin1String("]")) {
                --bracketDepth;
                if (bracketDepth < 0) {
                    errors << quesail::trText(QStringLiteral("%1括号不匹配。")).arg(label);
                    return false;
                }
            } else if (text == QLatin1String(")")) {
                if (parenDepth > 0) {
                    --parenDepth;
                } else if (allowTopLevelComma && bracketDepth > 0) {
                    // Doris RANGE half-open intervals use VALUES [lower, upper).
                    --bracketDepth;
                } else {
                    errors << quesail::trText(QStringLiteral("%1括号不匹配。")).arg(label);
                    return false;
                }
            } else if (text == QLatin1String(",") && !allowTopLevelComma && parenDepth == 0) {
                errors << quesail::trText(QStringLiteral("%1只允许填写单个表达式。")).arg(label);
                return false;
            }
        } else if (token.kind == sql::TokenKind::Word && parenDepth == 0) {
            if (forbiddenTopLevelKeywords.contains(text.toUpper())) {
                errors << quesail::trText(QStringLiteral("%1包含不允许的 SQL 关键字「%2」。")).arg(label, text);
                return false;
            }
        }
    }
    if (parenDepth != 0 || bracketDepth != 0) {
        errors << quesail::trText(QStringLiteral("%1括号未闭合。")).arg(label);
        return false;
    }
    return true;
}

bool validateColumnType(const QString &rawType,
                        const QString &columnName,
                        QStringList &errors) {
    const QString trimmed = rawType.trimmed();
    if (trimmed.isEmpty()) {
        errors << quesail::trText(QStringLiteral("字段「%1」缺少数据类型。")).arg(columnName);
        return false;
    }
    if (hasControlCharacters(rawType, false)) {
        errors << quesail::trText(QStringLiteral("字段「%1」的数据类型包含非法字符。")).arg(columnName);
        return false;
    }
    if (trimmed.toUtf8().size() > 512) {
        errors << quesail::trText(QStringLiteral("字段「%1」的数据类型过长。")).arg(columnName);
        return false;
    }
    const QByteArray bytes = trimmed.toUtf8();
    const auto lexed = sql::lex(std::string_view(bytes.constData(), static_cast<size_t>(bytes.size())),
                                sql::Dialect::MySQL);
    if (!lexed.diagnostics.empty()) {
        errors << quesail::trText(QStringLiteral("字段「%1」的数据类型引号或注释未闭合。")).arg(columnName);
        return false;
    }
    if (lexed.tokens.empty() || lexed.tokens.front().kind != sql::TokenKind::Word) {
        errors << quesail::trText(QStringLiteral("字段「%1」的数据类型格式无效。")).arg(columnName);
        return false;
    }

    static const QSet<QString> disallowedTypeTokens{
        QStringLiteral("DEFAULT"), QStringLiteral("NULL"),     QStringLiteral("NOT"),
        QStringLiteral("COMMENT"), QStringLiteral("CODEC"),    QStringLiteral("TTL"),
        QStringLiteral("KEY"),     QStringLiteral("AUTO_INCREMENT"),
        QStringLiteral("MATERIALIZED"), QStringLiteral("ALIAS"),
        QStringLiteral("EPHEMERAL"), QStringLiteral("SETTINGS"),
        QStringLiteral("DROP"),    QStringLiteral("ALTER"),    QStringLiteral("CREATE"),
        QStringLiteral("TRUNCATE"), QStringLiteral("INSERT"),  QStringLiteral("UPDATE"),
        QStringLiteral("DELETE"),  QStringLiteral("SELECT"),   QStringLiteral("UNION")};

    int parenDepth = 0;
    int angleDepth = 0;
    for (size_t idx = 0; idx < lexed.tokens.size(); ++idx) {
        const auto &token = lexed.tokens[idx];
        const QString text =
            QString::fromUtf8(bytes.mid(static_cast<int>(token.begin), static_cast<int>(token.end - token.begin)));
        if (token.kind == sql::TokenKind::Comment) {
            errors << quesail::trText(QStringLiteral("字段「%1」的数据类型不能包含 SQL 注释。")).arg(columnName);
            return false;
        }
        if (token.kind == sql::TokenKind::Symbol) {
            if (text == QLatin1String(";")) {
                errors << quesail::trText(QStringLiteral("字段「%1」的数据类型不能包含分号。")).arg(columnName);
                return false;
            }
            if (text == QLatin1String("(")) {
                ++parenDepth;
            } else if (text == QLatin1String(")")) {
                if (--parenDepth < 0) {
                    errors << quesail::trText(QStringLiteral("字段「%1」的数据类型括号不匹配。")).arg(columnName);
                    return false;
                }
            } else if (text == QLatin1String("<")) {
                ++angleDepth;
            } else if (text == QLatin1String(">")) {
                if (--angleDepth < 0) {
                    errors << quesail::trText(QStringLiteral("字段「%1」的数据类型尖括号不匹配。")).arg(columnName);
                    return false;
                }
            } else if (text == QLatin1String(">>")) {
                angleDepth -= 2;
                if (angleDepth < 0) {
                    errors << quesail::trText(QStringLiteral("字段「%1」的数据类型尖括号不匹配。")).arg(columnName);
                    return false;
                }
            } else if (parenDepth == 0 && angleDepth == 0) {
                errors << quesail::trText(QStringLiteral("字段「%1」的数据类型包含无效符号「%2」。")).arg(columnName, text);
                return false;
            }
        } else if (token.kind == sql::TokenKind::Word && parenDepth == 0 && angleDepth == 0) {
            const QString upper = text.toUpper();
            if (disallowedTypeTokens.contains(upper)) {
                errors << quesail::trText(QStringLiteral("字段「%1」的类型栏仅填写数据类型，勿包含「%2」。")).arg(columnName, text);
                return false;
            }
            if (idx > 0 && upper != QLatin1String("UNSIGNED") && upper != QLatin1String("PRECISION")) {
                errors << quesail::trText(QStringLiteral("字段「%1」的类型栏格式无效。")).arg(columnName);
                return false;
            }
        }
    }
    if (parenDepth != 0 || angleDepth != 0) {
        errors << quesail::trText(QStringLiteral("字段「%1」的数据类型括号未闭合。")).arg(columnName);
        return false;
    }
    return true;
}

QString normalizeClickHouseCodecInner(const QString &rawCodec) {
    const QString trimmed = rawCodec.trimmed();
    static const QRegularExpression codecWrapper(QStringLiteral(R"(^CODEC\s*\((.+)\)$)"),
                                                 QRegularExpression::CaseInsensitiveOption);
    const auto m = codecWrapper.match(trimmed);
    return m.hasMatch() ? m.captured(1).trimmed() : trimmed;
}

QString applyClickHouseNullableType(const QString &rawType, bool nullable) {
    const QString trimmed = rawType.trimmed();
    if (!nullable)
        return trimmed;
    static const QRegularExpression hasNullable(QStringLiteral(R"(\bNullable\s*\()"),
                                                QRegularExpression::CaseInsensitiveOption);
    if (hasNullable.match(trimmed).hasMatch())
        return trimmed;
    static const QRegularExpression lowCardinality(QStringLiteral(R"(^LowCardinality\s*\((.+)\)$)"),
                                                   QRegularExpression::CaseInsensitiveOption);
    const auto lcMatch = lowCardinality.match(trimmed);
    if (lcMatch.hasMatch())
        return QStringLiteral("LowCardinality(Nullable(%1))").arg(lcMatch.captured(1).trimmed());
    return QStringLiteral("Nullable(%1)").arg(trimmed);
}

bool isSimpleIdentifierLikeExpr(const QString &expr) {
    return !expr.contains(QLatin1Char('(')) && !expr.contains(QLatin1Char(')')) &&
           !expr.contains(QLatin1Char(',')) && !expr.contains(QLatin1Char(' ')) &&
           !expr.contains(QLatin1Char('.'));
}

QString formatClickHouseSettingValue(const QString &rawValue) {
    const QString trimmed = rawValue.trimmed();
    static const QRegularExpression numericRe(QStringLiteral(R"(^[+-]?\d+(?:\.\d+)?$)"));
    if (numericRe.match(trimmed).hasMatch())
        return trimmed;
    if (trimmed.compare(QLatin1String("true"), Qt::CaseInsensitive) == 0)
        return QStringLiteral("true");
    if (trimmed.compare(QLatin1String("false"), Qt::CaseInsensitive) == 0)
        return QStringLiteral("false");

    const QByteArray bytes = trimmed.toUtf8();
    const auto lexed = sql::lex(std::string_view(bytes.constData(), static_cast<size_t>(bytes.size())),
                                sql::Dialect::MySQL);
    if (lexed.diagnostics.empty() && lexed.tokens.size() == 1 &&
        lexed.tokens.front().kind == sql::TokenKind::String &&
        trimmed.startsWith(QLatin1Char('\'')) && trimmed.endsWith(QLatin1Char('\''))) {
        return trimmed;
    }
    return clickHouseStringLiteral(trimmed);
}

QStringList resolveDorisKeyColumns(const DorisTableSpec &spec) {
    QStringList keys;
    for (const QString &k : spec.keyColumns) {
        const QString trimmed = k.trimmed();
        if (!trimmed.isEmpty())
            keys << trimmed;
    }
    if (!keys.isEmpty())
        return keys;
    for (const auto &col : spec.columns) {
        if (col.isKey && !col.name.trimmed().isEmpty())
            keys << col.name.trimmed();
    }
    return keys;
}

const QSet<QString> &allowedDorisAggregates() {
    static const QSet<QString> kinds{
        QStringLiteral("SUM"),
        QStringLiteral("MAX"),
        QStringLiteral("MIN"),
        QStringLiteral("REPLACE"),
        QStringLiteral("REPLACE_IF_NOT_NULL"),
        QStringLiteral("HLL_UNION"),
        QStringLiteral("BITMAP_UNION"),
        QStringLiteral("QUANTILE_UNION"),
        QStringLiteral("GENERIC")};
    return kinds;
}

} // namespace

QString clickHouseEngineName(ClickHouseEngine engine) {
    switch (engine) {
    case ClickHouseEngine::MergeTree:
        return QStringLiteral("MergeTree");
    case ClickHouseEngine::ReplacingMergeTree:
        return QStringLiteral("ReplacingMergeTree");
    case ClickHouseEngine::SummingMergeTree:
        return QStringLiteral("SummingMergeTree");
    case ClickHouseEngine::AggregatingMergeTree:
        return QStringLiteral("AggregatingMergeTree");
    case ClickHouseEngine::CollapsingMergeTree:
        return QStringLiteral("CollapsingMergeTree");
    case ClickHouseEngine::ReplicatedMergeTree:
        return QStringLiteral("ReplicatedMergeTree");
    }
    return QStringLiteral("MergeTree");
}

QString dorisModelKeyword(DorisModelKind modelKind, bool starRocks) {
    switch (modelKind) {
    case DorisModelKind::Duplicate:
        return QStringLiteral("DUPLICATE KEY");
    case DorisModelKind::Aggregate:
        return QStringLiteral("AGGREGATE KEY");
    case DorisModelKind::Unique:
        return QStringLiteral("UNIQUE KEY");
    case DorisModelKind::PrimaryKey:
        return starRocks ? QStringLiteral("PRIMARY KEY") : QStringLiteral("UNIQUE KEY");
    }
    return QStringLiteral("DUPLICATE KEY");
}

QStringList validateClickHouseTableSpec(const ClickHouseTableSpec &spec) {
    QStringList errors;
    validateIdentifier(spec.database, QStringLiteral("数据库名"), false, errors);
    validateIdentifier(spec.tableName, QStringLiteral("表名"), true, errors);

    if (hasControlCharacters(spec.comment, true))
        errors << QStringLiteral("表注释不能包含空字符或非法控制字符。");

    if (spec.columns.isEmpty()) {
        errors << QStringLiteral("请至少添加一个字段。");
    }

    QSet<QString> columnNames;
    for (int i = 0; i < spec.columns.size(); ++i) {
        const auto &col = spec.columns.at(i);
        const QString colLabel = quesail::trText(QStringLiteral("第 %1 列名称")).arg(i + 1);
        const bool nameOk = validateIdentifier(col.name, colLabel, true, errors);
        const QString trimmedName = col.name.trimmed();
        if (nameOk) {
            if (columnNames.contains(trimmedName))
                errors << quesail::trText(QStringLiteral("字段名重复：%1。")).arg(trimmedName);
            else
                columnNames.insert(trimmedName);
        }
        validateColumnType(col.type, trimmedName.isEmpty() ? colLabel : trimmedName, errors);
        if (!col.defaultExpr.trimmed().isEmpty()) {
            validateSqlExpression(col.defaultExpr,
                                  quesail::trText(QStringLiteral("字段「%1」默认值")).arg(trimmedName),
                                  false,
                                  errors);
        }
        if (!col.codec.trimmed().isEmpty()) {
            const QString inner = normalizeClickHouseCodecInner(col.codec);
            if (inner.isEmpty()) {
                errors << quesail::trText(QStringLiteral("字段「%1」的 CODEC 参数不能为空。")).arg(trimmedName);
            } else {
                validateSqlExpression(inner,
                                      quesail::trText(QStringLiteral("字段「%1」CODEC")).arg(trimmedName),
                                      true,
                                      errors);
            }
        }
        if (hasControlCharacters(col.comment, true))
            errors << quesail::trText(QStringLiteral("字段「%1」注释不能包含空字符或非法控制字符。")).arg(trimmedName);
    }

    QStringList nonEmptyOrderBy;
    for (const QString &item : spec.orderBy) {
        const QString trimmed = item.trimmed();
        if (!trimmed.isEmpty())
            nonEmptyOrderBy << trimmed;
    }
    if (nonEmptyOrderBy.isEmpty()) {
        errors << quesail::trText(QStringLiteral("ClickHouse %1 引擎必须指定 ORDER BY 排序键。"))
                      .arg(clickHouseEngineName(spec.engine));
    } else {
        for (const QString &item : nonEmptyOrderBy) {
            if (item.compare(QLatin1String("tuple()"), Qt::CaseInsensitive) == 0)
                continue;
            if (isSimpleIdentifierLikeExpr(item) && !columnNames.isEmpty() && !columnNames.contains(item)) {
                errors << quesail::trText(QStringLiteral("ORDER BY 引用了不存在的字段：%1。")).arg(item);
            } else {
                validateSqlExpression(item, quesail::trText(QStringLiteral("ORDER BY 表达式「%1」")).arg(item), false, errors);
            }
        }
    }

    if (!spec.partitionBy.trimmed().isEmpty())
        validateSqlExpression(spec.partitionBy, QStringLiteral("PARTITION BY 表达式"), false, errors);

    if (!spec.primaryKey.trimmed().isEmpty())
        validateSqlExpression(spec.primaryKey, QStringLiteral("PRIMARY KEY 表达式"), true, errors);

    if (!spec.ttlExpr.trimmed().isEmpty())
        validateSqlExpression(spec.ttlExpr, QStringLiteral("TTL 表达式"), true, errors);

    if (spec.engine == ClickHouseEngine::ReplacingMergeTree && !spec.replacingVersionCol.trimmed().isEmpty()) {
        const QString verCol = spec.replacingVersionCol.trimmed();
        if (validateIdentifier(verCol, QStringLiteral("ReplacingMergeTree 版本列"), true, errors) &&
            !columnNames.isEmpty() && !columnNames.contains(verCol)) {
            errors << quesail::trText(QStringLiteral("ReplacingMergeTree 版本列不存在：%1。")).arg(verCol);
        }
    }

    if (spec.engine == ClickHouseEngine::ReplicatedMergeTree) {
        const QString zooPath = spec.replicatedZooPath.trimmed();
        const QString replicaName = spec.replicatedReplicaName.trimmed();
        if (zooPath.isEmpty())
            errors << QStringLiteral("ReplicatedMergeTree 必须填写 ZooKeeper 路径。");
        else if (hasControlCharacters(zooPath, false))
            errors << QStringLiteral("ZooKeeper 路径不能包含控制字符或空字符。");
        if (replicaName.isEmpty())
            errors << QStringLiteral("ReplicatedMergeTree 必须填写副本名称。");
        else if (hasControlCharacters(replicaName, false))
            errors << QStringLiteral("副本名称不能包含控制字符或空字符。");
    }

    static const QRegularExpression settingKeyRe(QStringLiteral(R"(^[A-Za-z_][A-Za-z0-9_]*$)"));
    for (auto it = spec.settings.cbegin(); it != spec.settings.cend(); ++it) {
        const QString key = it.key().trimmed();
        const QString val = it.value().trimmed();
        if (!settingKeyRe.match(key).hasMatch())
            errors << quesail::trText(QStringLiteral("SETTINGS 键名格式无效：%1。")).arg(it.key());
        if (val.isEmpty())
            errors << quesail::trText(QStringLiteral("SETTINGS 项「%1」的值不能为空。")).arg(key);
        else if (hasControlCharacters(val, false))
            errors << quesail::trText(QStringLiteral("SETTINGS 项「%1」的值包含非法字符。")).arg(key);
        else
            validateSqlExpression(val, quesail::trText(QStringLiteral("SETTINGS 项「%1」")).arg(key), false, errors);
    }

    return errors;
}

QStringList validateDorisTableSpec(const DorisTableSpec &spec) {
    QStringList errors;
    const bool isExternal = !isOlapInternalCatalogName(spec.catalog);
    if (isExternal)
        validateIdentifier(spec.catalog, QStringLiteral("Catalog 名"), true, errors);
    validateIdentifier(spec.database, QStringLiteral("数据库名"), isExternal, errors);
    validateIdentifier(spec.tableName, QStringLiteral("表名"), true, errors);

    if (hasControlCharacters(spec.comment, true))
        errors << QStringLiteral("表注释不能包含空字符或非法控制字符。");

    if (!isExternal && !spec.starRocks && spec.modelKind == DorisModelKind::PrimaryKey)
        errors << QStringLiteral("Apache Doris 不支持 PRIMARY KEY 模型，请切换为 StarRocks 或使用 UNIQUE KEY。");

    if (spec.columns.isEmpty())
        errors << QStringLiteral("请至少添加一个字段。");

    QSet<QString> columnNames;
    for (int i = 0; i < spec.columns.size(); ++i) {
        const auto &col = spec.columns.at(i);
        const QString colLabel = quesail::trText(QStringLiteral("第 %1 列名称")).arg(i + 1);
        const bool nameOk = validateIdentifier(col.name, colLabel, true, errors);
        const QString trimmedName = col.name.trimmed();
        if (nameOk) {
            if (columnNames.contains(trimmedName))
                errors << quesail::trText(QStringLiteral("字段名重复：%1。")).arg(trimmedName);
            else
                columnNames.insert(trimmedName);
        }
        validateColumnType(col.type, trimmedName.isEmpty() ? colLabel : trimmedName, errors);
        if (!col.defaultExpr.trimmed().isEmpty()) {
            validateSqlExpression(col.defaultExpr,
                                  quesail::trText(QStringLiteral("字段「%1」默认值")).arg(trimmedName),
                                  false,
                                  errors);
        }
        if (hasControlCharacters(col.comment, true))
            errors << quesail::trText(QStringLiteral("字段「%1」注释不能包含空字符或非法控制字符。")).arg(trimmedName);

        const QString agg = col.aggregateKind.trimmed().toUpper();
        if (!agg.isEmpty()) {
            if (isExternal || spec.modelKind != DorisModelKind::Aggregate) {
                errors << quesail::trText(QStringLiteral("仅 AGGREGATE KEY 模型支持为字段「%1」设置聚合类型。")).arg(trimmedName);
            } else if (!allowedDorisAggregates().contains(agg)) {
                errors << quesail::trText(QStringLiteral("字段「%1」的聚合类型无效：%2。")).arg(trimmedName, col.aggregateKind);
            }
        }
    }

    if (!spec.partitionByRangeOrList.trimmed().isEmpty()) {
        validateSqlExpression(spec.partitionByRangeOrList, QStringLiteral("PARTITION BY 定义"), true, errors);
    }

    if (isExternal) {
        QSet<QString> propKeys;
        for (int i = 0; i < spec.externalProperties.size(); ++i) {
            const QString k = spec.externalProperties.at(i).first.trimmed();
            const QString v = spec.externalProperties.at(i).second;
            if (k.isEmpty()) continue;
            if (hasControlCharacters(k, false) || hasControlCharacters(v, false)) {
                errors << quesail::trText(QStringLiteral("表属性「%1」包含非法控制字符。")).arg(k);
                continue;
            }
            const QString lower = k.toLower();
            if (propKeys.contains(lower))
                errors << quesail::trText(QStringLiteral("表属性键重复：%1。")).arg(k);
            propKeys.insert(lower);
        }
        return errors;
    }

    const QStringList keys = resolveDorisKeyColumns(spec);
    if (keys.isEmpty() && spec.modelKind != DorisModelKind::Duplicate) {
        errors << quesail::trText(QStringLiteral("%1 模型必须至少指定一个键列。"))
                      .arg(dorisModelKeyword(spec.modelKind, spec.starRocks));
    }
    QSet<QString> keySet;
    for (const QString &keyCol : keys) {
        if (!validateIdentifier(keyCol, QStringLiteral("键列"), true, errors))
            continue;
        if (keySet.contains(keyCol))
            errors << quesail::trText(QStringLiteral("键列重复：%1。")).arg(keyCol);
        keySet.insert(keyCol);
        if (!columnNames.isEmpty() && !columnNames.contains(keyCol))
            errors << quesail::trText(QStringLiteral("键列引用了不存在的字段：%1。")).arg(keyCol);
    }

    if (spec.modelKind == DorisModelKind::Aggregate) {
        for (const auto &col : spec.columns) {
            const QString trimmedName = col.name.trimmed();
            if (keySet.contains(trimmedName) && !col.aggregateKind.trimmed().isEmpty()) {
                errors << quesail::trText(QStringLiteral("Aggregate 模型的键列「%1」不能设置聚合类型。")).arg(trimmedName);
            }
        }
    }

    if (!spec.partitionByRangeOrList.trimmed().isEmpty()) {
        validateSqlExpression(spec.partitionByRangeOrList, QStringLiteral("PARTITION BY 定义"), true, errors);
    }

    if (!spec.distributedRandom) {
        QSet<QString> distSet;
        for (const QString &distCol : spec.distributedHashColumns) {
            const QString trimmed = distCol.trimmed();
            if (!validateIdentifier(trimmed, QStringLiteral("HASH 分布列"), true, errors))
                continue;
            if (distSet.contains(trimmed))
                errors << quesail::trText(QStringLiteral("HASH 分布列重复：%1。")).arg(trimmed);
            distSet.insert(trimmed);
            if (!columnNames.isEmpty() && !columnNames.contains(trimmed))
                errors << quesail::trText(QStringLiteral("HASH 分布列引用了不存在的字段：%1。")).arg(trimmed);
        }
    }

    if (spec.buckets <= 0 || spec.buckets > 65536)
        errors << QStringLiteral("分桶数（BUCKETS）必须为 1 至 65536 之间的整数。");

    if (spec.replicationNum <= 0 || spec.replicationNum > 32)
        errors << QStringLiteral("副本数（replication_num）必须为 1 至 32 之间的整数。");

    return errors;
}

QString buildClickHouseCreateTableSql(const ClickHouseTableSpec &spec) {
    if (!validateClickHouseTableSpec(spec).isEmpty())
        return {};

    constexpr auto kind = DatabaseKind::ClickHouse;
    QStringList columnLines;
    columnLines.reserve(spec.columns.size());
    for (const auto &col : spec.columns) {
        QString line = quoteOlapIdentifier(col.name, kind) + QLatin1Char(' ') +
                       applyClickHouseNullableType(col.type, col.nullable);
        if (!col.defaultExpr.trimmed().isEmpty())
            line += QStringLiteral(" DEFAULT ") + col.defaultExpr.trimmed();
        if (!col.comment.isEmpty())
            line += QStringLiteral(" COMMENT ") + clickHouseStringLiteral(col.comment);
        if (!col.codec.trimmed().isEmpty())
            line += QStringLiteral(" CODEC(%1)").arg(normalizeClickHouseCodecInner(col.codec));
        columnLines << line;
    }

    QString engineClause = clickHouseEngineName(spec.engine);
    if (spec.engine == ClickHouseEngine::ReplacingMergeTree) {
        if (!spec.replacingVersionCol.trimmed().isEmpty()) {
            engineClause += QStringLiteral("(%1)")
                                .arg(quoteOlapIdentifier(spec.replacingVersionCol, kind));
        } else {
            engineClause += QStringLiteral("()");
        }
    } else if (spec.engine == ClickHouseEngine::ReplicatedMergeTree) {
        engineClause += QStringLiteral("(%1, %2)")
                            .arg(clickHouseStringLiteral(spec.replicatedZooPath.trimmed()),
                                 clickHouseStringLiteral(spec.replicatedReplicaName.trimmed()));
    } else if (spec.engine == ClickHouseEngine::CollapsingMergeTree) {
        if (!spec.replacingVersionCol.trimmed().isEmpty()) {
            engineClause += QStringLiteral("(%1)")
                                .arg(quoteOlapIdentifier(spec.replacingVersionCol, kind));
        } else {
            engineClause += QStringLiteral("()");
        }
    } else {
        engineClause += QStringLiteral("()");
    }

    QStringList clauses;
    clauses << QStringLiteral("ENGINE = ") + engineClause;

    if (!spec.partitionBy.trimmed().isEmpty())
        clauses << QStringLiteral("PARTITION BY ") + spec.partitionBy.trimmed();

    if (!spec.primaryKey.trimmed().isEmpty()) {
        const QString pk = spec.primaryKey.trimmed();
        if (pk.startsWith(QLatin1Char('(')) && pk.endsWith(QLatin1Char(')'))) {
            clauses << QStringLiteral("PRIMARY KEY ") + pk;
        } else if (isSimpleIdentifierLikeExpr(pk)) {
            clauses << QStringLiteral("PRIMARY KEY (%1)").arg(quoteOlapIdentifier(pk, kind));
        } else {
            clauses << QStringLiteral("PRIMARY KEY (%1)").arg(pk);
        }
    }

    QStringList orderParts;
    bool hasTupleExpr = false;
    for (const QString &item : spec.orderBy) {
        const QString trimmed = item.trimmed();
        if (trimmed.isEmpty())
            continue;
        if (trimmed.compare(QLatin1String("tuple()"), Qt::CaseInsensitive) == 0) {
            hasTupleExpr = true;
            orderParts << QStringLiteral("tuple()");
        } else if (isSimpleIdentifierLikeExpr(trimmed)) {
            orderParts << quoteOlapIdentifier(trimmed, kind);
        } else {
            orderParts << trimmed;
        }
    }
    if (orderParts.size() == 1 && hasTupleExpr)
        clauses << QStringLiteral("ORDER BY tuple()");
    else
        clauses << QStringLiteral("ORDER BY (%1)").arg(orderParts.join(QStringLiteral(", ")));

    if (!spec.ttlExpr.trimmed().isEmpty())
        clauses << QStringLiteral("TTL ") + spec.ttlExpr.trimmed();

    if (!spec.settings.isEmpty()) {
        QStringList keys = spec.settings.keys();
        std::sort(keys.begin(), keys.end());
        QStringList pairs;
        pairs.reserve(keys.size());
        for (const QString &key : keys) {
            pairs << QStringLiteral("%1 = %2")
                         .arg(key.trimmed(), formatClickHouseSettingValue(spec.settings.value(key)));
        }
        clauses << QStringLiteral("SETTINGS ") + pairs.join(QStringLiteral(", "));
    }

    if (!spec.comment.isEmpty())
        clauses << QStringLiteral("COMMENT ") + clickHouseStringLiteral(spec.comment);

    const QString target = formatQualifiedTableName(spec.database, spec.tableName, kind);
    return QStringLiteral("CREATE TABLE %1 (\n    %2\n)\n%3;")
        .arg(target, columnLines.join(QStringLiteral(",\n    ")), clauses.join(QLatin1Char('\n')));
}

QString buildClickHouseAlterTtlSql(const QString &database,
                                    const QString &tableName,
                                    const QString &ttlExpr) {
    QStringList errors;
    validateIdentifier(database, QStringLiteral("数据库名"), false, errors);
    validateIdentifier(tableName, QStringLiteral("表名"), true, errors);
    if (ttlExpr.trimmed().isEmpty())
        errors << QStringLiteral("TTL 表达式不能为空。");
    else
        validateSqlExpression(ttlExpr, QStringLiteral("TTL 表达式"), true, errors);

    if (!errors.isEmpty())
        return {};

    const QString target = formatQualifiedTableName(database, tableName, DatabaseKind::ClickHouse);
    return QStringLiteral("ALTER TABLE %1 MODIFY TTL %2;").arg(target, ttlExpr.trimmed());
}

QString buildDorisCreateTableSql(const DorisTableSpec &spec) {
    if (!validateDorisTableSpec(spec).isEmpty())
        return {};

    const bool isExternal = !isOlapInternalCatalogName(spec.catalog);
    const DatabaseKind kind = spec.starRocks ? DatabaseKind::StarRocks : DatabaseKind::Doris;
    QStringList columnLines;
    columnLines.reserve(spec.columns.size());
    for (const auto &col : spec.columns) {
        QString line = quoteOlapIdentifier(col.name, kind) + QLatin1Char(' ') + col.type.trimmed();
        if (!isExternal && spec.modelKind == DorisModelKind::Aggregate && !col.aggregateKind.trimmed().isEmpty())
            line += QLatin1Char(' ') + col.aggregateKind.trimmed().toUpper();
        line += col.nullable ? QStringLiteral(" NULL") : QStringLiteral(" NOT NULL");
        if (!col.defaultExpr.trimmed().isEmpty())
            line += QStringLiteral(" DEFAULT ") + col.defaultExpr.trimmed();
        if (!col.comment.isEmpty())
            line += QStringLiteral(" COMMENT ") + dorisStringLiteral(col.comment);
        columnLines << line;
    }

    if (isExternal) {
        QStringList clauses;
        if (!spec.comment.isEmpty())
            clauses << QStringLiteral("COMMENT ") + dorisStringLiteral(spec.comment);
        if (!spec.partitionByRangeOrList.trimmed().isEmpty()) {
            const QString part = spec.partitionByRangeOrList.trimmed();
            clauses << (part.startsWith(QLatin1String("PARTITION BY"), Qt::CaseInsensitive)
                            ? part
                            : QStringLiteral("PARTITION BY ") + part);
        }
        QStringList propLines;
        for (int i = 0; i < spec.externalProperties.size(); ++i) {
            const QString k = spec.externalProperties.at(i).first.trimmed();
            if (k.isEmpty()) continue;
            propLines << QStringLiteral("    %1 = %2")
                             .arg(dorisDoubleQuotedProperty(k),
                                  dorisDoubleQuotedProperty(spec.externalProperties.at(i).second.trimmed()));
        }
        if (!propLines.isEmpty())
            clauses << QStringLiteral("PROPERTIES (\n%1\n)").arg(propLines.join(QStringLiteral(",\n")));
        const QString target = olapQualifiedTableName(spec.catalog, spec.database, spec.tableName, kind);
        return clauses.isEmpty()
                   ? QStringLiteral("CREATE TABLE %1 (\n    %2\n);")
                         .arg(target, columnLines.join(QStringLiteral(",\n    ")))
                   : QStringLiteral("CREATE TABLE %1 (\n    %2\n)\n%3;")
                         .arg(target, columnLines.join(QStringLiteral(",\n    ")), clauses.join(QLatin1Char('\n')));
    }

    QStringList effectiveKeys = resolveDorisKeyColumns(spec);
    if (effectiveKeys.isEmpty() && spec.modelKind == DorisModelKind::Duplicate)
        effectiveKeys << spec.columns.first().name.trimmed();

    QStringList quotedKeys;
    quotedKeys.reserve(effectiveKeys.size());
    for (const QString &key : effectiveKeys)
        quotedKeys << quoteOlapIdentifier(key, kind);

    QStringList clauses;
    clauses << QStringLiteral("ENGINE = OLAP");
    clauses << QStringLiteral("%1 (%2)")
                   .arg(dorisModelKeyword(spec.modelKind, spec.starRocks),
                        quotedKeys.join(QStringLiteral(", ")));

    if (!spec.comment.isEmpty())
        clauses << QStringLiteral("COMMENT ") + dorisStringLiteral(spec.comment);

    if (!spec.partitionByRangeOrList.trimmed().isEmpty()) {
        const QString part = spec.partitionByRangeOrList.trimmed();
        if (part.startsWith(QLatin1String("PARTITION BY"), Qt::CaseInsensitive))
            clauses << part;
        else
            clauses << QStringLiteral("PARTITION BY ") + part;
    }

    if (spec.distributedRandom) {
        clauses << QStringLiteral("DISTRIBUTED BY RANDOM BUCKETS %1").arg(spec.buckets);
    } else {
        QStringList distCols;
        for (const QString &col : spec.distributedHashColumns) {
            const QString trimmed = col.trimmed();
            if (!trimmed.isEmpty())
                distCols << quoteOlapIdentifier(trimmed, kind);
        }
        if (distCols.isEmpty())
            distCols = quotedKeys;
        clauses << QStringLiteral("DISTRIBUTED BY HASH(%1) BUCKETS %2")
                       .arg(distCols.join(QStringLiteral(", ")))
                       .arg(spec.buckets);
    }

    clauses << QStringLiteral("PROPERTIES (\n    %1 = %2\n)")
                   .arg(dorisDoubleQuotedProperty(QStringLiteral("replication_num")),
                        dorisDoubleQuotedProperty(QString::number(spec.replicationNum)));

    const QString target = formatQualifiedTableName(spec.database, spec.tableName, kind);
    return QStringLiteral("CREATE TABLE %1 (\n    %2\n)\n%3;")
        .arg(target, columnLines.join(QStringLiteral(",\n    ")), clauses.join(QLatin1Char('\n')));
}

} // namespace quesail
