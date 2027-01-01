#include "quesail/materialize.hpp"
#include "quesail/i18n.hpp"
#include "quesail/questdb.hpp"
#include "quesail/tdengine.hpp"
#include "quesail/iotdb.hpp"
#include "quesail/cnosdb.hpp"
#include "quesail/kwdb.hpp"
#include "quesail/analytical_jdbc.hpp"
#include "quesail/olap_workbench.hpp"
#include "clickhouse_table.hpp"
#include "databend_table.hpp"
#include "quesail/spanner.hpp"
#include "quesail/bigquery.hpp"
#include "quesail/warehouse_data_edit.hpp"
#include "data_generation_internal.hpp"
#include "data_generation_conflict.hpp"
#include "data_generation_scale.hpp"
#include "data_generation_unique.hpp"
#include "generation_rules.hpp"
#include "quesail/data_edit.hpp"
#include "quesail/manticore.hpp"
#include "quesail/result_export.hpp"
#include "quesail/access.hpp"
#include <QDateTime>
#include <QRandomGenerator>
#include <QUuid>
#include <QDate>
#include <QDateTime>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLocale>
#include <QMap>
#include <QRegularExpression>
#include <QSet>
#include <QTextCodec>

#include <algorithm>
#include <cmath>
#include <limits>

namespace quesail {
namespace {
using K = DatabaseKind;
using generation::Family;
using generation::fieldType;

const QVector<QPair<QString, QString>>& ruleOptions() {
    static const QVector<QPair<QString, QString>> choices{
        {"default", "数据库默认值"}, {"auto", "按类型自动生成"}, {"sequence", "递增整数"}, {"number", "数值分布"},
        {"name", "随机姓名"}, {"regex", "正则文本"}, {"temporal", "日期 / 时间分布"},
        {"choice", "加权候选值"}, {"enum", "枚举候选值"}, {"foreign", "引用已有外键"}, {"series", "文本加序号"},
        {"constant", "固定值"}, {"null", "NULL"}
    };
    return choices;
}

QString integerRange(qint64 low, qint64 high) {
    return QString::number(low) + ".." + QString::number(high);
}
bool sqliteRowId(const TableDefinition& table, const TableColumn& column, K kind) {
    return kind == K::SQLite && !table.withoutRowid && column.primaryKey == 1 &&
           column.type.compare("INTEGER", Qt::CaseInsensitive) == 0 &&
           primaryKeyColumns(table).size() == 1;
}
}

QStringList generationRuleLabels() {
    QStringList out;
    for (const auto& option : ruleOptions()) out << option.second;
    return out;
}

QStringList generationRuleKeys() {
    QStringList out;
    for (const auto& option : ruleOptions()) out << option.first;
    return out;
}

static QString generationRuleExampleFor(const QString& kind,const TableColumn& column,K driver) {
    const auto type=fieldType(column,driver);
    if (kind == "auto") return generation::autoRuleExample(type);
    if (kind == "enum" && !type.enumValues.isEmpty())
        return QString::fromUtf8(QJsonDocument(QJsonArray::fromStringList(type.enumValues)).toJson(QJsonDocument::Compact));
    if (kind == "sequence") return "auto";
    if (kind == "regex") return type.width == 1 ? "[A-Z]" : "[A-Z0-9]{2,8}";
    if (kind == "name") return "中文";
    if (kind == "number") {
        const auto name = column.name.toLower();
        return type.family == Family::Integer && (name == "age" || name == "年龄")
            ? QString("18..80") : generation::numericRuleExample(type);
    }
    if (kind == "temporal") {
        if (type.family == Family::Time) return "00:00:00..23:59:59";
        const auto end = QDate::currentDate();
        return end.addDays(-29).toString(Qt::ISODate) + ".." + end.toString(Qt::ISODate);
    }
    if (kind == "choice") {
        if (type.family == Family::Set && !type.setValues.isEmpty()) {
            const int weight = std::max(1, 100 / int(type.setValues.size()));
            QStringList items;
            for (const auto& v : type.setValues) items << v + '@' + QString::number(weight);
            return items.join(';');
        }
        if (type.family == Family::Boolean) return "true@50;false@50";
        if (type.family == Family::Integer || type.family == Family::Decimal || type.family == Family::Year) return "1@70;2@30";
        return "A@70;B@30";
    }
    if (kind == "series") return !type.width || type.width >= 8 ? "sample_" : QString{};
    if (kind == "constant") {
        if (type.family == Family::Enum) return type.enumValues.value(0);
        if (type.family == Family::Binary) return "hex:00";
        if (type.family == Family::Boolean) return "true";
        if (type.family == Family::Date) return QDate::currentDate().toString(Qt::ISODate);
        if (type.family == Family::Time) return "12:00:00";
        if (type.family == Family::DateTime) return QDate::currentDate().toString(Qt::ISODate) + " 12:00:00";
        if (type.family == Family::Integer || type.family == Family::Decimal) return "1";
        return type.width && type.width < 6 ? QString("a") : QString("sample");
    }
    return {};
}

QString generationRuleExample(const QString& kind,const TableColumn& column) {
    return generationRuleExampleFor(kind,column,K::Unknown);
}

QJsonObject suggestedGenerationRules(const TableDefinition& table, K kind) {
    const bool caseInsensitive = kind == K::SQLite || isMySqlFamily(kind) || kind == K::SQLServer;
    QSet<QString> foreignExact;
    QSet<QString> foreignFolded;
    for (const auto& constraint : table.objects)
        if (constraint.kind == TableObjectKind::ForeignKey &&
            (constraint.enabled || usesNativePostgres(kind)))
            for (const auto& column : constraint.columns) {
                foreignExact.insert(column);
                foreignFolded.insert(column.toCaseFolded());
            }
    QJsonObject result;
    QSet<int> skipUniqueDefaults;
    for (int colIdx = 0; colIdx < int(table.columns.size()); ++colIdx) {
        const auto& column = table.columns[colIdx];
        const auto type = fieldType(column,kind);
        const auto name = column.name.toLower();
        const bool defaultValue = generation::readOnlyColumn(column) ||
                                  sqliteRowId(table, column, kind) || !column.defaultExpression.isEmpty();
        const bool isForeign = foreignExact.contains(column.name) ||
                               (caseInsensitive && foreignFolded.contains(column.name.toCaseFolded()));
        if (defaultValue || isForeign) skipUniqueDefaults.insert(colIdx);
        QString rule = "default";
        QString overrideValue;
        const bool asciiOnlyCharset = isMySqlFamily(kind) && [&] {
            const auto cs = column.collation.isEmpty() ? table.charset.toLower() : column.collation.section('_', 0, 0).toLower();
            return !cs.isEmpty() && !cs.startsWith("utf") && !cs.startsWith("gb");
        }();
        const QStringList checkChoices = (!defaultValue && !isForeign && type.family != Family::Enum)
            ? generation::checkChoiceValues(table, column.name, column.domainCheckExpression) : QStringList{};
        const auto lenBounds = (!defaultValue && !isForeign && type.family == Family::Text)
            ? generation::checkLengthBounds(table, column.name, column.domainCheckExpression)
            : std::optional<QPair<int, int>>{};
        if (isForeign && !generation::readOnlyColumn(column)) rule = "foreign";
        else if (!defaultValue) {
            if (generation::requiresEnumRule(column, type, kind)) rule = "enum";
            else if (type.family == Family::Enum && !type.enumValues.isEmpty()) rule = "enum";
            else if (!checkChoices.isEmpty()) {
                rule = "choice";
                const int w = std::max(1, 100 / int(checkChoices.size()));
                QStringList weighted;
                for (const auto& v : checkChoices) weighted << v + '@' + QString::number(w);
                overrideValue = weighted.join(';');
            } else if (type.family == Family::Set && !type.setValues.isEmpty()) rule = "choice";
            else if (type.family == Family::Year) rule = "number";
            else if (type.family == Family::Uuid || type.family == Family::Json || type.family == Family::Xml ||
                     type.family == Family::Inet || type.family == Family::Interval || type.family == Family::Array)
                rule = "auto";
            else if (type.family == Family::Composite || type.family == Family::Binary)
                rule = column.nullable ? "null" : "auto";
            else if (type.family == Family::Integer && (column.primaryKey || name == "id")) rule = "sequence";
            else if (type.family == Family::Integer &&
                     (name.startsWith("is_") || name.startsWith("has_")) &&
                     column.domainCheckExpression.isEmpty()) {
                rule = "choice";
                overrideValue = QStringLiteral("0@50;1@50");
            } else if (type.family == Family::Integer || type.family == Family::Decimal) rule = "number";
            else if (type.family == Family::Date || type.family == Family::Time || type.family == Family::DateTime) rule = "temporal";
            else if (type.family == Family::Boolean) rule = "choice";
            else if (type.family == Family::Text) {
                const QString semMode = generation::semanticAutoModeForColumn(
                    column, type, lenBounds ? lenBounds->second : 0, asciiOnlyCharset);
                if (!semMode.isEmpty() && (!lenBounds || lenBounds->first <= 1)) {
                    rule = "auto";
                    overrideValue = semMode;
                } else if (column.primaryKey) rule = "series";
                else if ((name == "name" || name == "full_name" || name == "姓名") &&
                         (!type.width || type.width >= 3) && !lenBounds) rule = "name";
                else {
                    rule = "regex";
                    if (lenBounds) {
                        const int lo = std::max(1, lenBounds->first);
                        const int hi = type.width > 0 ? std::min(type.width, lenBounds->second) : lenBounds->second;
                        overrideValue = lo == hi ? QStringLiteral("[A-Z0-9]{%1}").arg(lo)
                                                 : QStringLiteral("[A-Z0-9]{%1,%2}").arg(lo).arg(std::max(lo, hi));
                    }
                }
            } else if (column.nullable) rule = "null";
        }
        auto value = !overrideValue.isEmpty() ? overrideValue
                   : (rule == "enum" ? QString{} : generationRuleExampleFor(rule,column,kind));
        if (rule == "name" && asciiOnlyCharset) {
            value = "英文";
            if (type.width && type.width < 14) {
                rule = "regex";
                value = generationRuleExample(rule, column);
            }
        }
        if (rule == "number" && type.family == Family::Integer) {
            const auto bounds = generation::checkBounds(table, column.name, generation::integerBounds(type, kind),
                                                        column.domainCheckExpression);
            const qint64 low = (name == "age" || name == "年龄") ? 18 : 1;
            const qint64 high = low == 18 ? 80 : 100;
            if (bounds.min <= bounds.max)
                value = integerRange(std::clamp(low, bounds.min, bounds.max),
                                     std::clamp(high, bounds.min, bounds.max));
        } else if (rule == "number" && type.family == Family::Decimal) {
            const int scale = generation::decimalScale(type);
            const auto decBounds = generation::decimalCheckBounds(
                table, column.name, scale, generation::decimalBounds(type, scale), column.domainCheckExpression);
            value = generation::numericRuleExample(type, decBounds);
            if (column.domainCheckExpression.isEmpty() &&
                (name.contains("price") || name.contains("amount") || name.contains("money") ||
                 name.contains("balance") || name.contains("fee") || name.contains("cost") ||
                 name.contains("salary") || name.contains("total") ||
                 name.contains(QStringLiteral("金额")) || name.contains(QStringLiteral("价格")))) {
                qint64 unit = 1;
                for (int i = 0; i < scale; ++i) unit *= 10;
                const qint64 lo = std::clamp(10 * unit, decBounds.min, decBounds.max);
                const qint64 hi = std::clamp(999 * unit, lo, decBounds.max);
                if (decBounds.min <= decBounds.max) {
                    const auto fmt = [scale](qint64 v) {
                        QString t = QString::number(v);
                        if (!scale) return t;
                        const bool neg = t.startsWith('-');
                        if (neg) t.remove(0, 1);
                        t = t.rightJustified(scale + 1, '0');
                        t.insert(int(t.size()) - scale, '.');
                        return neg ? ('-' + t) : t;
                    };
                    value = fmt(lo) + ".." + fmt(hi);
                }
            }
        }
        result.insert(column.name, QJsonObject{{"kind", rule}, {"value", value}});
    }
    generation::applyUniqueRuleDefaults(table, kind, skipUniqueDefaults, result);
    // Constrain generated values for single-column RANGE/LIST partition keys so inserts hit defined partitions.
    if (table.partitionSpec.enabled && int(table.partitionSpec.keyColumns.size()) == 1 &&
        !table.partitionSpec.partitions.isEmpty()) {
        const QString partKey = table.partitionSpec.keyColumns.at(0).trimmed();
        const PartitionStrategy strat = table.partitionSpec.strategy;
        for (const auto& column : table.columns) {
            const bool isPartKey = caseInsensitive
                ? (column.name.compare(partKey, Qt::CaseInsensitive) == 0)
                : (column.name == partKey);
            if (!isPartKey || generation::readOnlyColumn(column))
                continue;
            const auto type = fieldType(column, kind);
            auto unquoteLit = [](QString s) {
                s = s.trimmed();
                if (s.size() >= 2 && s.startsWith(QLatin1Char('\'')) && s.endsWith(QLatin1Char('\'')))
                    return s.mid(1, int(s.size()) - 2);
                return s;
            };
            if (strat == PartitionStrategy::List || strat == PartitionStrategy::ListColumns) {
                QStringList choices;
                for (const auto& p : table.partitionSpec.partitions) {
                    if (p.boundKind == PartitionBoundKind::Default || p.listValues.trimmed().isEmpty())
                        continue;
                    for (const QString& raw : p.listValues.split(QLatin1Char(','), Qt::SkipEmptyParts)) {
                        const QString lit = unquoteLit(raw);
                        if (!lit.isEmpty() && !choices.contains(lit))
                            choices.append(lit);
                    }
                }
                if (!choices.isEmpty()) {
                    const int weight = std::max(1, 100 / int(choices.size()));
                    QStringList weighted;
                    for (const QString& c : choices)
                        weighted.append(c + QLatin1Char('@') + QString::number(weight));
                    result.insert(column.name, QJsonObject{{"kind", "choice"}, {"value", weighted.join(QLatin1Char(';'))}});
                }
            } else if (strat == PartitionStrategy::Range || strat == PartitionStrategy::RangeColumns) {
                auto isSentinel = [](const QString& s) {
                    const QString u = s.trimmed().toUpper();
                    return u.isEmpty() || u == QLatin1String("MAXVALUE") || u == QLatin1String("MINVALUE");
                };
                if (type.family == Family::Integer) {
                    QVector<qint64> nums;
                    for (const auto& p : table.partitionSpec.partitions) {
                        if (p.boundKind == PartitionBoundKind::Default) continue;
                        for (const QString& raw : QStringList{p.lowerBound, p.upperBound}) {
                            if (isSentinel(raw)) continue;
                            bool ok = false;
                            const qint64 v = unquoteLit(raw).toLongLong(&ok);
                            if (ok) nums.append(v);
                        }
                    }
                    if (!nums.isEmpty()) {
                        std::sort(nums.begin(), nums.end());
                        const qint64 minV = nums.first();
                        const qint64 maxV = nums.last();
                        const qint64 lo = (int(nums.size()) == 1) ? std::max<qint64>(0, minV - 10) : minV;
                        const qint64 hi = (maxV > lo) ? (maxV - 1) : lo;
                        result.insert(column.name, QJsonObject{{"kind", "number"}, {"value", integerRange(lo, hi)}});
                    }
                } else if (type.family == Family::Date || type.family == Family::DateTime) {
                    QVector<QDate> dates;
                    static const QRegularExpression kIsoDateRe(QStringLiteral(R"((\d{4}-\d{2}-\d{2}))"));
                    for (const auto& p : table.partitionSpec.partitions) {
                        if (p.boundKind == PartitionBoundKind::Default) continue;
                        for (const QString& raw : QStringList{p.lowerBound, p.upperBound}) {
                            if (isSentinel(raw)) continue;
                            const auto m = kIsoDateRe.match(raw);
                            if (m.hasMatch()) {
                                const QDate d = QDate::fromString(m.captured(1), Qt::ISODate);
                                if (d.isValid()) dates.append(d);
                            }
                        }
                    }
                    if (!dates.isEmpty()) {
                        std::sort(dates.begin(), dates.end());
                        const QDate lo = (int(dates.size()) == 1) ? dates.first().addDays(-30) : dates.first();
                        const QDate hi = (dates.last() > lo) ? dates.last().addDays(-1) : lo;
                        result.insert(column.name, QJsonObject{
                            {"kind", "temporal"},
                            {"value", lo.toString(Qt::ISODate) + QStringLiteral("..") + hi.toString(Qt::ISODate)}
                        });
                    }
                }
            }
            break;
        }
    }
    return result;
}

namespace generation {
namespace {
constexpr int referencePoolLimit = 4096;
constexpr qsizetype referenceBytesLimit = 24 * 1024 * 1024;
constexpr qsizetype batchBytesLimit = 1024 * 1024;
constexpr qsizetype previewBytesLimit = 256 * 1024;
constexpr qsizetype uniqueBytesLimit = 32 * 1024 * 1024;

QueryResult execute(Database& db, const QString& sql, const Cancellation& cancel, QueryLimits limits = {},
                    const QVector<QVariant>& parameters = {}) {
    if (cancel->load()) fail("操作已停止");
    const auto result = parameters.isEmpty() ? db.execute(sql, limits, cancel)
                                            : db.executeBound(sql, parameters, limits, cancel);
    if (result.cancelled) fail("操作已停止");
    if (!result.error.isEmpty()) fail(result.error);
    if (result.cellTruncated) fail("外键或元数据的单元格超过可完整读取的大小");
    return result;
}

QString dbCharset(Database& db, K driver, const TableDefinition& table, const Cancellation& cancel) {
    if (!table.charset.isEmpty()) return table.charset.toLower();
    if (driver==K::ManticoreSearch || driver==K::BigQuery || isSpanner(driver)) return "utf8";
    QString sql;
    if (driver == K::SQLite) sql = "PRAGMA encoding";
    else if (usesNativePostgres(driver)) sql = "SHOW server_encoding";
    else if (usesOracleSql(driver)) sql = "SELECT VALUE FROM NLS_DATABASE_PARAMETERS WHERE PARAMETER='NLS_CHARACTERSET'";
    else if (isMySqlFamily(driver)) sql = "SELECT @@character_set_database";
    if (sql.isEmpty()) return {};
    const auto result = execute(db, sql, cancel);
    return result.rows.isEmpty() ? QString{} : result.rows.front().front().toString().toLower();
}

QString codecName(const QString& charset) {
    if (charset == "utf8mb4" || charset == "utf8mb3" || charset == "utf8" || charset == "al32utf8")
        return "UTF-8";
    if (charset == "latin1" || charset == "we8mswin1252" || charset == "win1252") return "Windows-1252";
    if (charset == "sql_ascii" || charset == "us7ascii") return "US-ASCII";
    if (charset == "utf16" || charset == "ucs2") return "UTF-16BE";
    if (charset == "utf16le") return "UTF-16LE";
    if (charset == "sjis") return "Shift_JIS";
    return charset;
}

struct Field {
    const TableColumn* definition = nullptr;
    FieldType type;
    Rule rule;
    QTextCodec* codec = nullptr;
    QString charset;
    IntegerBounds bounds;
    bool omitted = false;
    bool foreignUnavailable = false;
    bool unique = false;
    QSet<QString> seen;
};
struct ForeignPool {
    QVector<int> fields;
    QVector<int> referenceFields;
    QStringList referenceColumnNames;
    QVector<QVector<QVariant>> rows;
    QString name, reference;
    bool unique = false;
    bool selfReferencing = false;
};

int fieldIndex(const TableDefinition& table, const QString& name, K driver) {
    const auto sensitivity = driver == K::SQLite || isMySqlFamily(driver) || driver == K::SQLServer
        ? Qt::CaseInsensitive : Qt::CaseSensitive;
    for (int i = 0; i < table.columns.size(); ++i)
        if (table.columns[i].name.compare(name, sensitivity) == 0) return i;
    return -1;
}

QVector<TableObject> readForeignKeys(Database& db, const ConnectionProfile& p, const TableDefinition& table,
                                    const Cancellation& cancel, const std::function<QString(const QVariant&, K)>& literal) {
    const auto driver = p.driver;
    QString sql;
    const auto quoted = [&](const QString& value) { return literal(value, driver); };
    if (driver == K::SQLite) {
        const auto schema = table.node.schema.isEmpty() ? QString("main") : table.node.schema;
        sql = "SELECT id,[from]," + quoted(schema) + ",[table],[to] FROM pragma_foreign_key_list(" +
              quoted(table.node.object) + "," + quoted(schema) + ") ORDER BY id,seq";
    } else if (usesNativePostgres(driver) && !isDistributedPostgres(driver)) {
        sql = "SELECT c.conname,a.attname,n.nspname,r.relname,b.attname FROM pg_constraint c"
              " JOIN pg_class r ON r.oid=c.confrelid JOIN pg_namespace n ON n.oid=r.relnamespace"
              " JOIN LATERAL generate_subscripts(c.conkey,1) AS ord(i) ON true"
              " JOIN pg_attribute a ON a.attrelid=c.conrelid AND a.attnum=c.conkey[ord.i]"
              " JOIN pg_attribute b ON b.attrelid=c.confrelid AND b.attnum=c.confkey[ord.i]"
              " WHERE c.contype='f' AND c.conrelid=" + quoted(tableQualifiedName(p, table.node)) +
              "::regclass ORDER BY c.conname,ord.i";
    } else {
        QVector<TableObject> out;
        for (const auto& object : table.objects)
            if (object.kind == TableObjectKind::ForeignKey &&
                (object.enabled || usesNativePostgres(driver))) out << object;
        return out;
    }
    QueryLimits limits;
    limits.maxRows = 10000;
    const auto records = execute(db, sql, cancel, limits);
    if (records.truncated) fail("外键元数据未完整读取");
    QVector<TableObject> out;
    for (const auto& row : records.rows) {
        const auto key = row[0].toString();
        if (out.isEmpty() || out.back().name != key) {
            TableObject object;
            object.kind = TableObjectKind::ForeignKey;
            object.name = driver == K::SQLite ? key : row[0].toString();
            object.referenceSchema = row[2].toString();
            object.referenceTable = row[3].toString();
            out << object;
        }
        out.back().columns << row[1].toString();
        out.back().referenceColumns << row[4].toString();
    }
    return out;
}

QVector<int> indexFields(const TableDefinition& table, const TableObject& object, K driver) {
    QStringList columns = object.columns;
    if (columns.isEmpty()) {
        try { columns = parseIdentifierList(object.expression, driver); }
        catch (const std::exception&) { return {}; }
    }
    QVector<int> fields;
    for (const auto& column : columns) {
        const auto field = fieldIndex(table, column, driver);
        if (field < 0) return {};
        fields << field;
    }
    return fields;
}

QVector<QVector<int>> uniqueKeys(const TableDefinition& table, K driver) {
    QVector<QVector<int>> out;
    for (const auto& k : collectUniqueKeys(table, driver)) out << k.columns;
    return out;
}

QVector<QVector<int>> estimatedIndexes(const TableDefinition& table, K driver, int& skipped) {
    QVector<QVector<int>> out;
    const auto primary = primaryKeyColumns(table);
    if (!primary.isEmpty() && !isMySqlFamily(driver) &&
        !(driver == K::SQLite && (table.withoutRowid || sqliteRowId(table, table.columns[primary.front()], driver))))
        out << primary;
    for (const auto& object : table.objects) {
        if (object.kind != TableObjectKind::Index) continue;
        const auto fields = indexFields(table, object, driver);
        if (!object.predicate.isEmpty() || fields.isEmpty() ||
            (!object.method.isEmpty() && object.method.compare("btree", Qt::CaseInsensitive) != 0)) {
            ++skipped;
            continue;
        }
        out << fields;
    }
    return out;
}
bool containsUniqueKey(const QVector<QVector<int>>& keys, const QVector<int>& fields) {
    return std::any_of(keys.begin(), keys.end(), [&](const auto& key) {
        return std::all_of(key.begin(), key.end(), [&](int index) { return fields.contains(index); });
    });
}

QVector<ForeignPool> foreignPools(Database& db, const ConnectionProfile& p, const TableDefinition& table,
                                 const QVector<TableObject>& constraints, const QVector<QVector<int>>& keys,
                                 QVector<Field>& fields, bool preview, const Cancellation& cancel) {
    QVector<ForeignPool> pools;
    QSet<int> used;
    qsizetype bytesLeft = referenceBytesLimit;
    const auto driver = p.driver;
    const auto identifier = [&](const QString& field) { return quoteIdentifier(field, driver); };
    for (const auto& constraint : constraints) {
        QVector<int> members;
        for (const auto& column : constraint.columns) {
            const int field = fieldIndex(table, column, driver);
            if (field < 0) fail(quesail::trText(QStringLiteral("外键字段元数据不完整：%1")).arg(column));
            members << field;
        }
        if (std::none_of(members.begin(), members.end(), [&](int index) { return fields[index].rule.kind == "foreign"; }))
            continue;
        if (std::any_of(members.begin(), members.end(), [&](int index) { return fields[index].rule.kind != "foreign"; }))
            fail(quesail::trText(QStringLiteral("复合外键所有字段都需同时选择引用已有外键：%1")).arg(constraint.columns.join(", ")));
        if (std::any_of(members.begin(), members.end(), [&](int index) { return used.contains(index); }))
            fail(quesail::trText(QStringLiteral("同一字段参与多个自动外键，请为重叠字段指定一致的固定值：%1")).arg(constraint.columns.join(", ")));
        for (const int field : members) used.insert(field);
        if (constraint.referenceTable.isEmpty()) fail("外键的目标表不可见");
        auto reference = table.node;
        reference.kind = "table";
        reference.object = constraint.referenceTable;
        if (!constraint.referenceDatabase.isEmpty()) reference.database=constraint.referenceDatabase;
        if (!constraint.referenceSchema.isEmpty()) {
            if (isMySqlFamily(driver)) reference.database = constraint.referenceSchema;
            else reference.schema = constraint.referenceSchema;
        }
        auto references = constraint.referenceColumns;
        if (references.isEmpty() || std::any_of(references.begin(), references.end(), [](const auto& s) { return s.isEmpty(); })) {
            const auto parent = readTableDefinition(db, p, reference, cancel, false);
            references.clear();
            for (const int key : primaryKeyColumns(parent)) references << parent.columns[key].name;
        }
        if (references.size() != members.size()) fail(quesail::trText(QStringLiteral("外键的目标列数和本地列数不一致：%1")).arg(constraint.name));
        QStringList columns, predicates;
        for (const auto& ref : references) {
            const auto key = "parent_key." + identifier(ref);
            columns << key;
            predicates << key + " IS NOT NULL";
        }
        ForeignPool pool;
        pool.fields = members;
        pool.name = constraint.name;
        pool.reference = tableQualifiedName(p, reference);
        const auto sens = (driver == K::SQLite || isMySqlFamily(driver) || driver == K::SQLServer)
            ? Qt::CaseInsensitive : Qt::CaseSensitive;
        const bool sameSchema = (isMySqlFamily(driver) ? (reference.database.compare(table.node.database, sens) == 0)
                                                       : (reference.schema.compare(table.node.schema, sens) == 0));
        const bool allNullable = std::all_of(members.begin(), members.end(), [&](int idx) { return fields[idx].definition->nullable; });
        if (sameSchema && reference.object.compare(table.node.object, sens) == 0 && allNullable) {
            pool.selfReferencing = true;
            for (const auto& refCol : references) {
                pool.referenceFields << fieldIndex(table, refCol, driver);
                pool.referenceColumnNames << identifier(refCol);
            }
        }
        // Each UNIQUE subset of the local columns must be new, and must
        // stay unique even when the corresponding parent tuple is wider.
        QVector<QVector<int>> uniqueParts;
        QStringList keyPredicates;
        for (const auto& key : keys) {
            QVector<int> positions;
            QStringList comparisons;
            for (const auto index : key) {
                const int at = members.indexOf(index);
                if (at < 0) break;
                positions << at;
                comparisons << "existing_row." + identifier(fields[index].definition->name) + " = " + columns[at];
            }
            if (positions.size() == key.size()) {
                uniqueParts << std::move(positions);
                keyPredicates << "(" + comparisons.join(" AND ") + ")";
            }
        }
        pool.unique = !uniqueParts.isEmpty();
        if (pool.unique)
            predicates << "NOT EXISTS (SELECT 1 FROM " + tableQualifiedName(p, table.node) +
                          " existing_row WHERE " + keyPredicates.join(" OR ") + ")";
        const auto limit = QString::number(referencePoolLimit);
        const auto prefix = driver == K::SQLServer ? "SELECT TOP (" + limit + ") " : QString("SELECT ");
        auto sql = prefix + columns.join(", ") + " FROM " + tableQualifiedName(p, reference) +
                   " parent_key WHERE " + predicates.join(" AND ") + " ORDER BY " + columns.join(", ");
        if (usesOracleSql(driver) || usesSchemaOnlyJdbc(driver))
            sql = "SELECT * FROM (" + sql + ") WHERE ROWNUM <= " + limit;
        else if (driver != K::SQLServer) sql += " LIMIT " + limit;
        if (bytesLeft < 1024) fail("外键采样超过总内存上限");
        QueryLimits limits;
        limits.maxRows = referencePoolLimit;
        limits.maxBytes = std::min<qsizetype>(4 * 1024 * 1024, bytesLeft);
        limits.rejectInvalidTextEncoding = true;
        auto result = execute(db, sql, cancel, limits);
        bytesLeft -= result.cachedBytes;
        if (pool.unique) {
            QVector<QSet<QString>> seen(uniqueParts.size());
            for (auto& row : result.rows) {
                QStringList rowKeys;
                bool duplicate = false;
                for (int i = 0; i < uniqueParts.size(); ++i) {
                    QString key;
                    for (const int column : uniqueParts[i]) {
                        const auto value = row[column].toString();
                        key += QString::number(value.size()) + ':' + value;
                    }
                    if (seen[i].contains(key)) {
                        duplicate = true;
                        break;
                    }
                    rowKeys << std::move(key);
                }
                if (duplicate) continue;
                for (int i = 0; i < rowKeys.size(); ++i) seen[i].insert(std::move(rowKeys[i]));
                pool.rows << std::move(row);
            }
        } else pool.rows = std::move(result.rows);
        if (pool.rows.isEmpty()) {
            if (!preview && !pool.selfReferencing)
                fail(quesail::trText(QStringLiteral("目标表没有可用引用键，请先填充父表或修改外键规则：%1")).arg(pool.reference));
            if (!pool.selfReferencing)
                for (const int index : members) fields[index].foreignUnavailable = true;
        }
        pools << std::move(pool);
    }
    for (int i = 0; i < fields.size(); ++i)
        if (fields[i].rule.kind == "foreign" && !used.contains(i))
            fail(quesail::trText(QStringLiteral("字段没有可用的外键元数据：%1")).arg(fields[i].definition->name));
    return pools;
}

QTextCodec* storageCodec(const Field& field) {
    if (field.codec) return field.codec;
    return QTextCodec::codecForName("UTF-8");
}
int textBytes(const QString& value, const Field& field) {
    if (field.charset == "utf8mb3" || field.charset == "ucs2")
        for (const QChar ch : value) if (ch.isHighSurrogate()) fail("字段字符集不支持四字节 Unicode 字符");
    QTextCodec::ConverterState state(QTextCodec::IgnoreHeader);
    const auto bytes = storageCodec(field)->fromUnicode(value.constData(), value.size(), &state);
    if (state.invalidChars) fail(quesail::trText(QStringLiteral("字段字符集 %1 无法表示生成内容")).arg(field.charset));
    return int(bytes.size());
}

int columnCharacters(const QString& value) {
    int characters = 0;
    for (const QChar ch : value)
        if (!ch.isLowSurrogate()) ++characters;
    return characters;
}
void validateValue(const Field& field, const QVariant& value, K kind) {
    try {
        if (!value.isValid() || value.isNull()) {
            if (!field.definition->nullable || field.definition->primaryKey) fail("字段不允许 NULL");
            return;
        }
        if (field.type.family == Family::Text) {
            const auto text = value.toString();
            const int bytes = textBytes(text, field);
            if (bytes > 65536) fail("文本超过每个生成字段 64 KiB 上限");
            const auto limit = field.type.width;
            auto count = field.type.widthInBytes ? bytes : columnCharacters(text);
            if (kind == K::SQLServer && field.type.name.startsWith('n')) count = int(text.size());
            if (usesOracleSql(kind) && text.isEmpty() && !field.definition->nullable)
                fail("Oracle 将空字符串视为 NULL");
            if (kind != K::SQLite && limit && count > limit)
                fail(quesail::trText(QString("生成内容长度 %1 超出声明长度 %2")).arg(count).arg(limit));
        } else if (field.type.family == Family::Integer) {
            bool ok = false;
            const auto n = value.toLongLong(&ok);
            if (ok && (n < field.bounds.min || n > field.bounds.max))
                fail("整数超出声明类型或简单 CHECK 的范围");
        } else if (field.type.family == Family::Binary && value.userType() == QMetaType::QByteArray &&
                   field.type.width && kind != K::SQLite && value.toByteArray().size() > field.type.width)
            fail("二进制内容超出字段长度");
    } catch (const std::exception& e) {
        fail(field.definition->name + "：" + QString::fromUtf8(e.what()));
    }
}

int typedBytes(const Field& field, const QVariant& value, K driver) {
    if (!field.omitted && !field.foreignUnavailable && (!value.isValid() || value.isNull())) return 0;
    const auto& type = field.type;
    if (type.family == Family::Enum && isMySqlFamily(driver)) return type.enumValues.size() > 255 ? 2 : 1;
    if (type.family == Family::Boolean) return 1;
    if (type.family == Family::Integer) {
        if (driver == K::SQLite && !field.omitted) {
            const auto n = value.toLongLong();
            if (n == 0 || n == 1) return 0;
            for (const int bytes : {1, 2, 3, 4, 6}) {
                const auto half = qint64(1) << (bytes * 8 - 1);
                if (n >= -half && n < half) return bytes;
            }
            return 8;
        }
        if (type.name == "tinyint") return 1;
        if (type.name == "smallint" || type.name == "int2" || type.name == "smallserial") return 2;
        if (type.name == "mediumint") return 3;
        if (type.name == "bigint" || type.name == "int8" || type.name == "bigserial" || driver == K::SQLite)
            return 8;
        return 4;
    }
    if (type.family == Family::Date || type.family == Family::DateTime || type.family == Family::Time) {
        if (driver == K::SQLite && !field.omitted) return textBytes(value.toString(), field);
        return type.family == Family::Date ? 4 : 8;
    }
    if (type.family == Family::Decimal) {
        if (type.precision && (type.name == "decimal" || type.name == "numeric" || type.name == "number")) {
            if (isMySqlFamily(driver)) {
                const auto groupBytes = [](int digits) { return (digits / 9) * 4 + ((digits % 9) + 1) / 2; };
                const int scale = std::clamp(type.scale, 0, type.precision);
                return groupBytes(type.precision - scale) + groupBytes(scale);
            }
            return 4 + (type.precision + 3) / 4 * 2;
        }
        return type.name == "float" || type.name == "real" ? 4 : 8;
    }
    if (type.family == Family::Uuid || type.name == "uuid" || type.name == "uniqueidentifier") return 16;
    if (type.family == Family::Inet) return 16;
    if (type.family == Family::Interval) return 16;
    if (type.family == Family::Year) return 1;
    if (field.omitted || field.foreignUnavailable) {
        // Server-owned defaults and computed values have no local sample.
        if (!field.foreignUnavailable && field.definition->nullable && field.definition->defaultExpression.isEmpty() &&
            field.definition->generatedExpression.isEmpty()) return 0;
        return std::min(32, type.width ? type.width : 32) * (field.charset.startsWith("utf-16") ? 2 : 1) + 2;
    }
    int bytes = value.userType() == QMetaType::QByteArray ? int(value.toByteArray().size()) :
                textBytes(value.toString(), field);
    const bool fixed = type.name == "char" || type.name == "character" || type.name == "nchar" || type.name == "binary";
    if (fixed && type.width > 0)
        bytes += std::max(0, type.width - columnCharacters(value.toString())) *
                 (field.charset.startsWith("utf-16") || field.charset == "utf16le" ? 2 : 1);
    if (isMySqlFamily(driver)) {
        if (fixed) return bytes;
        if (type.name == "tinytext" || type.name == "tinyblob") return bytes + 1;
        if (type.name == "mediumtext" || type.name == "mediumblob") return bytes + 3;
        if (type.name == "longtext" || type.name == "longblob") return bytes + 4;
        if (type.width && (type.name == "varchar" || type.name == "varbinary")) {
            const int width = field.charset == "utf8mb4" ? 4 : field.charset.startsWith("utf8") ? 3 :
                              field.charset == "latin1" || type.name == "varbinary" ? 1 : 4;
            return bytes + (qint64(type.width) * width <= 255 ? 1 : 2);
        }
        return bytes + 2;
    }
    if (driver == K::SQLite) return bytes;
    return bytes + (bytes <= 126 ? 1 : 4);
}

qint64 rowCount(QString text) {
    static const QRegularExpression grouped("^[0-9]{1,3}(?:,[0-9]{3})+$");
    text = text.trimmed().replace(QChar(0xff0c), ',');
    if (grouped.match(text).hasMatch()) text.remove(',');
    bool ok = false;
    const auto rows = text.toLongLong(&ok);
    if (!ok || rows <= 0) fail("行数须为正整数，例如 100,000,000,000,000");
    return rows;
}
long double capacity(const QString& text) {
    static const QRegularExpression syntax(R"rx(^\s*([0-9]+(?:\.[0-9]+)?)\s*(B|[KMGTPE]I?B)?\s*$)rx",
                                           QRegularExpression::CaseInsensitiveOption);
    const auto match = syntax.match(text);
    if (!match.hasMatch()) fail("容量格式示例为 20 GB、1.5 TiB 或 500000 B");
    auto bytes = static_cast<long double>(match.captured(1).toDouble());
    const auto unit = match.captured(2).toUpper();
    if (unit.size() >= 2) {
        const int power = QString("KMGTPE").indexOf(unit.front()) + 1;
        for (int i = 0; i < power; ++i) bytes *= unit.contains('I') ? 1024 : 1000;
    }
    if (!std::isfinite(bytes) || bytes <= 0) fail("容量须为有限正数");
    return bytes;
}
QString sizeText(long double bytes) {
    const QStringList units{"B", "KiB", "MiB", "GiB", "TiB", "PiB", "EiB", "ZiB", "YiB"};
    int unit = 0;
    while (bytes >= 1024 && unit + 1 < units.size()) { bytes /= 1024; ++unit; }
    return QLocale().toString(double(bytes), 'f', unit ? 2 : 0) + ' ' + units[unit];
}
QString rowText(qint64 count) { return QLocale().toString(count); }

int rowOverhead(K driver, int fields) {
    const auto nullBytes = (fields + 7) / 8;
    if (driver == K::SQLite) return 8 + fields;
    if (usesNativePostgres(driver)) return 28 + nullBytes;
    if (isMySqlFamily(driver)) return 20 + nullBytes;
    return 24 + nullBytes;
}

QVector<QVariant> makeRow(QVector<Field>& fields, const QVector<ForeignPool>& pools, K driver,
                           qint64 row, Random& random, bool enforceUnique, qsizetype& uniqueBytes,
                           CompositeUniqueTracker* tracker = nullptr) {
    QVector<QVariant> values(fields.size());
    for (const auto& pool : pools) {
        if (pool.rows.isEmpty()) continue;
        if (pool.selfReferencing && !pool.unique &&
            (row == 0 || std::uniform_int_distribution<int>(0, 99)(random) < 15)) {
            for (const int idx : pool.fields) values[idx] = QVariant{};
            continue;
        }
        const auto key = pool.unique && enforceUnique ? (row % pool.rows.size()) :
            std::uniform_int_distribution<qint64>(0, pool.rows.size() - 1)(random);
        const auto& entry = pool.rows[int(key)];
        for (int i = 0; i < pool.fields.size(); ++i) values[pool.fields[i]] = entry[i];
    }
    for (int i = 0; i < fields.size(); ++i) {
        auto& field = fields[i];
        if (field.omitted || field.foreignUnavailable) continue;
        auto& value = values[i];
        if (field.rule.generate) {
            const bool distinct = enforceUnique && field.unique && field.rule.kind != "sequence" &&
                                  field.rule.kind != "series" && field.rule.kind != "null";
            for (int attempt = 0; ; ++attempt) {
                try { value = field.rule.generate(row, random); }
                catch (const std::exception& e) { fail(field.definition->name + "：" + QString::fromUtf8(e.what())); }
                if (!distinct) break;
                const auto key = value.toString();
                if (!field.seen.contains(key)) {
                    uniqueBytes += key.size() * 2 + 80;
                    if (uniqueBytes <= uniqueBytesLimit) field.seen.insert(key);
                    break;
                }
                if (attempt >= 63) break;
            }
        }
        validateValue(field, value, driver);
    }
    if (enforceUnique && tracker && !tracker->keys().isEmpty()) {
        for (int attempt = 0; attempt < 64 && tracker->contains(values); ++attempt) {
            int keyIdx = -1;
            tracker->contains(values, &keyIdx);
            if (keyIdx < 0) break;
            bool changed = false;
            for (const auto& pool : pools) {
                if (pool.rows.size() <= 1 || pool.unique) continue;
                const bool overlaps = std::any_of(pool.fields.begin(), pool.fields.end(), [&](int idx) {
                    return tracker->keys().at(keyIdx).columns.contains(idx);
                });
                if (!overlaps) continue;
                const auto& entry = pool.rows[int(std::uniform_int_distribution<qint64>(0, pool.rows.size() - 1)(random))];
                for (int i = 0; i < pool.fields.size(); ++i) values[pool.fields[i]] = entry[i];
                changed = true;
            }
            for (const int idx : tracker->keys().at(keyIdx).columns) {
                if (idx < 0 || idx >= int(fields.size()) || !fields[idx].rule.generate || fields[idx].rule.kind == "constant") continue;
                values[idx] = fields[idx].rule.generate(row + attempt + 1, random);
                validateValue(fields[idx], values[idx], driver);
                changed = true;
            }
            if (!changed) break;
        }
        tracker->record(values);
    }
    return values;
}

QString parameter(int ordinal, K driver, const FieldType& type, const TableColumn& column, bool notNull) {
    if (usesNativePostgres(driver) || driver == K::DuckDb) return "$" + QString::number(ordinal);
    if (usesPostgresJdbcBindings(driver)) {
        const bool needsCast = notNull && (
            !column.resolvedBaseType.isEmpty() ||
            type.family == Family::Enum || type.family == Family::Uuid || type.family == Family::Json ||
            type.family == Family::Xml || type.family == Family::Inet || type.family == Family::Interval ||
            type.family == Family::Array || type.family == Family::Composite ||
            type.family == Family::Date || type.family == Family::Time ||
            type.family == Family::DateTime || type.family == Family::Decimal);
        if (needsCast) {
            const QString castName = !column.catalogTypeCastName.isEmpty() ? column.catalogTypeCastName : column.type;
            if (generation::isSafeSqlCastType(castName))
                return "CAST(? AS " + castName + ")";
        }
        return QStringLiteral("?");
    }
    if (driver == K::Firebird || driver == K::Db2) return QStringLiteral("?");
    if (!usesOracleSql(driver) && !usesSchemaOnlyJdbc(driver)) return "?" + QString::number(ordinal);
    const auto bind = driver != K::Oracle ? QString("?") : ":" + QString::number(ordinal);
    if (!notNull) return bind;
    if (type.family == Family::Date)
        return "TO_DATE(" + bind + ", 'YYYY-MM-DD')";
    if (type.family == Family::DateTime) {
        if (type.timeZone) return "TO_TIMESTAMP_TZ(" + bind + ", 'YYYY-MM-DD HH24:MI:SS TZH:TZM')";
        return "TO_TIMESTAMP(" + bind + ", 'YYYY-MM-DD HH24:MI:SS')";
    }
    return bind;
}
}

void generateTable(Database& db, const ConnectionProfile& profile, const TableTask& task,
                   const Cancellation& cancel, TableTaskResult& outcome, const GenerationProgress& progress,
                   const std::function<QString(const QVariant&, K)>& literal,const std::function<void()>& beginWrite,
                   const std::function<void()>& commitAndReopenTx, bool inTransaction) {
    const auto driver = profile.driver;
    const bool cql=isCqlFamily(driver);
    const bool tdengine=driver==K::Tdengine;
    const bool iotdb=driver==K::IoTDb;
    const bool cnos=driver==K::CnosDb;
    const auto table = readTableDefinition(db, profile, task.node, cancel);
    const bool kwdbSeries=driver==K::KwDb && kwdbTimeSeries(table.node);
    if (cnos && !task.generation.preview && !cnosDbCanWrite(profile,table)) fail("请选择可写的 CnosDB 时序表");
    if (iotdb && !task.generation.preview && !iotdbCanWrite(profile,table))
        fail("请选择可写的 IoTDB 表或设备");
    if (tdengine && !task.generation.preview && !tdengineCanWrite(profile,table))
        fail("请选择可写的 TDengine 普通表或子表");
    if (driver==K::QuestDb && !task.generation.preview &&
        (!canInsertQuestDbRows(profile,table) || db.transactionState()!=TransactionState::Active))
        fail("QuestDB 数据生成需要向未启用去重的可写表开启插入事务");
    if (driver==K::Access && !task.generation.preview && !accessLocalTable(table.node))
        fail("请选择本地 Access 表生成数据。");
    if (hasOlapWorkbench(driver) && !task.generation.preview && table.engine!="OLAP") fail("数据生成需要内部 OLAP 表。");
    if (driver==K::Databend && !task.generation.preview && table.engine!="FUSE")
        fail("Databend 数据生成需要普通 FUSE 表。");
    if (driver==K::ClickHouse && !task.generation.preview && table.engine!="Memory" &&
        (!table.engine.endsWith("MergeTree") || table.engine.startsWith("Replicated") || table.engine.startsWith("Shared")))
        fail("ClickHouse 数据生成需要本地 MergeTree 或 Memory 表。");
    if (driver==K::ManticoreSearch && !task.generation.preview && !manticoreLocalRt(table.node))
        fail("数据生成适用于 Manticore 本地实时表。");
    const auto tableName = tableQualifiedName(profile, task.node);
    const auto format = task.generation.size;
    const auto storage = task.generation.sizeMode == GenerationSizeMode::Capacity;
    if (!task.generation.preview && !storage && (format.isEmpty() ? task.maxRows : rowCount(format)) > maximumGenerationRows)
        fail(quesail::trText(QString("每次最多写入 %1 行。更大规模可使用预览估算。")).arg(rowText(maximumGenerationRows)));
    if (!task.generation.preview && isMySqlFamily(driver) && driver != K::Dolt &&
        table.engine.compare("InnoDB", Qt::CaseInsensitive) != 0)
        fail("写入整批数据需要 InnoDB 事务表");
    if (driver==K::Materialize && !task.generation.preview && !canEditMaterializeRows(profile,table))
        fail("Materialize 数据生成需要普通可写表与支持精确绑定的字段。");
    const auto charset = (iotdb || cnos || isStreamingSql(driver))?QString("utf8"):dbCharset(db, driver, table, cancel);
    const auto foreign = (cql || tdengine || iotdb || cnos || driver==K::QuestDb || isStreamingSql(driver)) ? QVector<TableObject>{} : readForeignKeys(db, profile, table, cancel, literal);
    const auto uniqueSpecs = driver==K::ClickHouse ? QVector<UniqueKeySpec>{} : collectUniqueKeys(table, driver);
    const auto keys = uniqueKeys(table, driver);
    const auto singleUniqueCols = singleColumnUniqueFields(uniqueSpecs);
    QSet<int> sequenceAutoCols;
    QVector<Field> fields;
    QSet<QString> known;
    for (const auto& column : table.columns) known.insert(column.name);
    for (auto it = task.generationRules.begin(); it != task.generationRules.end(); ++it)
        if (!known.contains(it.key())) fail(quesail::trText(QStringLiteral("规则字段已不存在：%1")).arg(it.key()));

    QSet<QString> charsets;
    bool fallback = false;
    QStringList insertColumns;
    QVector<int> insertIndices;
    for (const auto& column : table.columns) {
        Field field;
        field.definition = &column;
        field.type = fieldType(column,driver);
        field.bounds = field.type.family == Family::Integer ?
            checkBounds(table, column.name, integerBounds(field.type, driver), column.domainCheckExpression) : IntegerBounds{};
        field.charset = charset;
        if (isMySqlFamily(driver) && !column.collation.isEmpty()) field.charset = column.collation.section('_', 0, 0).toLower();
        if (driver == K::SQLServer && field.type.name.startsWith('n')) field.charset = "utf-16le";
        if (driver == K::SQLServer && column.attributes.contains("_UTF8", Qt::CaseInsensitive)) field.charset = "utf8";
        field.codec = field.charset.isEmpty() ? nullptr : QTextCodec::codecForName(codecName(field.charset).toLatin1());
        if (field.type.family == Family::Text) {
            if (field.codec) charsets.insert(field.charset);
            else fallback = true;
        }
        if (driver==K::Phoenix && !phoenixScalarColumn(column))
            fail(quesail::trText(QStringLiteral("Phoenix 数据生成仅支持标量字段：%1")).arg(column.name));
        if (driver==K::GBase8a && !gbaseScalarColumn(column))
            fail(quesail::trText(QStringLiteral("GBase 8a 数据生成仅支持标量字段：%1")).arg(column.name));
        if (driver==K::Exasol && !exasolScalarColumn(column))
            fail(quesail::trText(QStringLiteral("Exasol 数据生成仅支持标量字段：%1")).arg(column.name));
        if (driver==K::Teradata && !teradataScalarColumn(column))
            fail(quesail::trText(QStringLiteral("Teradata 数据生成仅支持标量字段：%1")).arg(column.name));
        if (driver==K::Vertica && !verticaScalarColumn(column))
            fail(quesail::trText(QStringLiteral("Vertica 数据生成仅支持标量字段：%1")).arg(column.name));
        const auto config = task.generationRules.value(column.name).toObject();
        std::optional<qint64> start;
        try {
            if (config.value("kind") == "sequence" &&
                config.value("value").toString().compare("auto", Qt::CaseInsensitive) == 0) {
                const auto q = execute(db, "SELECT MAX(" + quoteIdentifier(column.name, driver) +
                                           ") FROM " + tableName, cancel);
                if (q.rows.size() != 1 || q.rows.front().isEmpty()) fail("未读取到目标字段当前最大值");
                const auto current = q.rows.front().front();
                if (!current.isValid() || current.isNull()) start = std::max<qint64>(1, field.bounds.min);
                else {
                    bool ok = false;
                    const auto last = current.toLongLong(&ok);
                    if (!ok || last == std::numeric_limits<qint64>::max()) fail("当前最大值无法继续递增");
                    start = std::max(last + 1, field.bounds.min);
                }
                sequenceAutoCols.insert(int(fields.size()));
            } else if (!task.generation.preview && config.value("kind") == "series" &&
                       singleUniqueCols.contains(int(fields.size()))) {
                start = querySeriesStartOffset(db, profile, table, column, config.value("value").toString(), cancel, inTransaction);
            }
            if (cql && column.type=="uuid" && config.value("kind").toString("default")=="default") {
                field.rule = {"cqlUuid",[](qint64,Random& random) {
                    QByteArray bytes(16,Qt::Uninitialized);
                    for (auto& byte:bytes) byte=char(random()&0xff);
                    bytes[6]=char((quint8(bytes[6])&0x0f)|0x40);
                    bytes[8]=char((quint8(bytes[8])&0x3f)|0x80);
                    return QUuid::fromRfc4122(bytes).toString(QUuid::WithoutBraces);
                },{}};
            } else if (tdengine && tdengineTag(column)) {
                if (config.value("kind").toString("default")!="default" && config.value("kind")!="skip")
                    fail("TDengine 标签由目标表的标签值决定");
                field.rule = {"skip",{},{}};
            } else if (iotdb && !column.protectedReason.isEmpty()) {
                if (!QStringList{"default","skip"}.contains(config.value("kind").toString("default")))
                    fail("IoTDB 设备属性或逻辑测点由原对象管理");
                field.rule={"skip",{},{}};
            } else {
                std::optional<IntegerBounds> decBounds;
                if (field.type.family == Family::Decimal) {
                    const int scale = decimalScale(field.type);
                    decBounds = decimalCheckBounds(table, column.name, scale, decimalBounds(field.type, scale),
                                                   column.domainCheckExpression);
                }
                field.rule = prepareRule(column, field.type, driver, field.bounds, config, start, decBounds);
            }
            if (cql && !column.protectedReason.isEmpty() && field.rule.generate)
                fail("该 CQL 类型需要使用数据库原生 INSERT。");
        } catch (const std::exception& e) {
            fail(column.name + "：" + QString::fromUtf8(e.what()));
        }
        field.omitted = !field.rule.generate && field.rule.kind != "foreign";
        if (driver==K::ClickHouse && !field.omitted &&
            (!clickHouseCachedScalar(column.type) || !clickHouseStoredField(column)))
            fail(quesail::trText(QStringLiteral("当前 ClickHouse 字段需要使用原生 SQL 生成：%1")).arg(column.name));
        field.unique = containsUniqueKey(keys, {int(fields.size())});
        if (field.omitted && !column.nullable && column.defaultExpression.isEmpty() &&
            !readOnlyColumn(column) && !sqliteRowId(table, column, driver))
            fail(quesail::trText(QStringLiteral("非空字段没有数据库默认值，请指定生成规则：%1")).arg(column.name));
        const bool routesInsert = driver == K::TdSql && column.name == table.tdSqlShardKey;
        if (routesInsert && field.omitted && !column.autoIncrement && !task.generation.preview)
            fail(quesail::trText(QStringLiteral("请为非自增的 TDSQL 分表键配置生成规则：%1")).arg(column.name));
        // The proxy needs an explicit NULL to route an auto-increment shard key.
        if (!field.omitted || (routesInsert && column.autoIncrement)) {
            insertColumns << (driver==K::Phoenix?phoenixColumnName(column):quoteIdentifier(column.name, driver));
            insertIndices << int(fields.size());
        }
        fields << std::move(field);
    }

    auto pools = foreignPools(db, profile, table, foreign, keys, fields, task.generation.preview, cancel);
    auto count = storage ? qint64(0) : format.isEmpty() ? qint64(task.maxRows) : rowCount(format);
    if (!storage && count <= 0) fail("行数须大于零");
    const int samples = storage ? 128 : int(std::min<qint64>(count, 128));
    const int overhead = rowOverhead(driver, int(fields.size()));
    int skippedIndexes = 0;
    const auto indexes = estimatedIndexes(table, driver, skippedIndexes);
    const auto clustered = isMySqlFamily(driver) ? primaryKeyColumns(table) : QVector<int>{};
    long double dataBytes = 0, indexBytes = 0;
    QVector<QVector<QVariant>> sampleRows;
    qsizetype sampleBytes = 0, uniqueBytes = 0;
    Random previewRandom(task.generation.seed);
    auto previewPools = pools;
    for (int i = 0; i < samples; ++i) {
        if (cancel->load()) fail("操作已停止");
        auto values = makeRow(fields, previewPools, driver, i, previewRandom, false, uniqueBytes);
        for (auto& pool : previewPools) {
            if (!pool.selfReferencing || pool.rows.size() >= 16) continue;
            QVector<QVariant> keyRow;
            bool okKey = true;
            for (const int rf : pool.referenceFields) {
                if (rf < 0 || !values[rf].isValid() || values[rf].isNull()) { okKey = false; break; }
                keyRow << values[rf];
            }
            if (okKey) pool.rows << std::move(keyRow);
        }
        dataBytes += overhead;
        qsizetype bytes = 0;
        QVector<int> sizes;
        sizes.reserve(fields.size());
        for (int j = 0; j < fields.size(); ++j) {
            const auto size = typedBytes(fields[j], values[j], driver);
            sizes << size;
            dataBytes += size;
            bytes += values[j].userType() == QMetaType::QByteArray ? values[j].toByteArray().size() :
                     values[j].toString().size() * 2;
        }
        int rowLink = 12;
        for (const int field : clustered) rowLink += sizes[field];
        for (const auto& index : indexes) {
            indexBytes += rowLink;
            for (const int field : index) indexBytes += sizes[field];
        }
        if (task.generation.preview && sampleRows.size() < 12 && sampleBytes + bytes <= previewBytesLimit) {
            sampleBytes += bytes;
            sampleRows << std::move(values);
        }
    }
    const auto average = (dataBytes + indexBytes) / samples;
    if (storage) {
        const auto planned = std::floor(capacity(format) / average);
        if (planned < 1) fail("指定容量不足以容纳一行");
        if (planned >= static_cast<long double>(std::numeric_limits<qint64>::max()))
            fail("估算行数超出 64 位整数范围");
        count = static_cast<qint64>(planned);
    }
    if (task.generation.preview) {
        const auto encoding = QStringList(charsets.values()).join(", ");
        outcome.report = quesail::trText(QString("估算 %1 行，共约 %2，平均 %3 B/行。数据约 %4，常见索引约 %5。"))
            .arg(rowText(count), sizeText(average * count), QLocale().toString(double(average), 'f', 1),
                 sizeText(dataBytes / samples * count), sizeText(indexBytes / samples * count));
        if (!encoding.isEmpty()) outcome.report += quesail::trText(QStringLiteral(" 字符集 %1。")).arg(encoding);
        if (fallback) outcome.report += quesail::trText(QStringLiteral(" 未知字符集按 UTF-8 估算。"));
        outcome.report += quesail::trText(QStringLiteral("\n按生成样本和常见行、索引开销估算。事务日志、压缩和实际空页另计。"));
        if (skippedIndexes)
            outcome.report += quesail::trText(QString(" 有 %1 个复杂索引未计入。")).arg(skippedIndexes);
        if (count > maximumGenerationRows)
            outcome.report += quesail::trText(QString(" 此规模仅估算，单次最多写入 %1 行。")).arg(rowText(maximumGenerationRows));
        for (const auto& pool : pools) {
            if (pool.rows.isEmpty())
                outcome.report += quesail::trText(QStringLiteral("\n%1 没有可用父键，外键仅按类型估算。写入前需准备父表数据。")).arg(pool.reference);
            else if (pool.unique && count > pool.rows.size())
                outcome.report += quesail::trText(QString("\n自动外键 %1 仅采到 %2 个可用候选键，无法满足整批唯一性。"))
                    .arg(pool.name, rowText(pool.rows.size()));
        }
        for (int i = 0; i < fields.size(); ++i)
            if (fields[i].omitted) outcome.result.columns << quesail::trText(QStringLiteral("%1（数据库默认）")).arg(fields[i].definition->name);
            else if (fields[i].foreignUnavailable) outcome.result.columns << quesail::trText(QStringLiteral("%1（无父键）")).arg(fields[i].definition->name);
            else outcome.result.columns << fields[i].definition->name;
        outcome.result.rows = std::move(sampleRows);
        outcome.rows = count;
        return;
    }
    if (count > maximumGenerationRows)
        fail(quesail::trText(QString("估算目标约 %1 行。单次最多写入 %2 行。")).arg(rowText(count), rowText(maximumGenerationRows)));
    for (const auto& field : fields) {
        if (field.rule.kind == "sequence" && field.rule.sequenceStart) {
            const auto start = *field.rule.sequenceStart;
            if (start > std::numeric_limits<qint64>::max() - (count - 1) ||
                start + (count - 1) > field.bounds.max)
                fail(quesail::trText(QStringLiteral("递增规则超出字段类型或 CHECK 范围：%1")).arg(field.definition->name));
        }
        if (count > 1 && field.unique && field.rule.kind == "constant" &&
            task.generation.conflictPolicy == GenerationConflictPolicy::AbortRollback)
            fail(quesail::trText(QStringLiteral("唯一字段不能为多行使用同一个固定值：%1")).arg(field.definition->name));
        if (field.unique && field.rule.kind == "enum" && count > field.type.enumValues.size() &&
            task.generation.conflictPolicy == GenerationConflictPolicy::AbortRollback)
            fail(quesail::trText(QStringLiteral("枚举候选值数量不足，无法满足字段唯一约束：%1")).arg(field.definition->name));
    }

    if (isSpanner(driver) && (count>10000 || insertIndices.isEmpty() || count*insertIndices.size()>20000))
        fail("Spanner 单次生成最多 10000 行和 20000 个显式值。");
    const bool trino=isTrinoFamily(driver) || driver==K::Dremio;
    const bool warehouse=hasOlapWorkbench(driver) || driver==K::ClickHouse || driver==K::Databend || driver==K::Hive || usesTranswarpWarehouse(driver) || usesSparkObjectDialect(driver) || driver==K::Impala;
    if (warehouse && (count>1000 || insertColumns.isEmpty()))
        fail("单次生成最多 1000 行，至少需要一个显式写入字段。");
    if (trino && (count>1000 || insertIndices.isEmpty() || count*insertIndices.size()>10000))
        fail("单次生成最多 1000 行、10000 个字段值。");
    if (beginWrite && !warehouse && !trino && driver!=K::BigQuery) beginWrite();
    Random random(task.generation.seed);
    for (auto& pool : pools) {
        if (pool.unique && count > pool.rows.size()) fail(quesail::trText(QStringLiteral("自动外键的可用唯一键数量不足：%1")).arg(pool.name));
        std::shuffle(pool.rows.begin(), pool.rows.end(), random);
    }
    if (driver==K::BigQuery) {
        if (count>1000 || insertIndices.isEmpty() || count*insertIndices.size()>10000)
            fail("BigQuery 单次生成最多 1000 行或 10000 个显式值。");
        QVector<QVector<QVariant>> rows;
        for (qint64 row=0;row<count;++row) {
            if (cancel->load()) fail("BigQuery 数据生成已停止。");
            const auto generated=makeRow(fields,pools,driver,row,random,true,uniqueBytes);
            QVector<QVariant> values;
            for (const auto field : insertIndices) values<<generated[field];
            rows<<std::move(values);
        }
        const auto committed=appendBigQueryRows(db,profile,table,insertIndices,rows,cancel);
        outcome.rows=committed.inserted;
        outcome.error=committed.error;
        outcome.cancelled=committed.cancelled;
        outcome.commitUnknown=committed.commitUnknown;
        outcome.rolledBack=committed.rolledBack;
        outcome.applied=outcome.rows==count && outcome.error.isEmpty() && !outcome.cancelled;
        outcome.report=quesail::trText(QString("已确认写入 BigQuery %1 行。")).arg(outcome.rows);
        if (progress) progress(outcome.rows,count);
        return;
    }
    if (cql || tdengine || iotdb || cnos || kwdbSeries) {
        if (kwdbSeries && count>1000) fail("KWDB 时序表单次生成最多 1000 行。");
        if (cnos && count>1000) fail("CnosDB 单次生成最多 1000 行");
        if (iotdb && count>1000) fail("IoTDB 单次生成最多 1000 行");
        qint64 ticksPerMillisecond=0;
        if (iotdb) {
            const auto vars=execute(db,"SHOW VARIABLES",cancel);
            for (const auto& entry:vars.rows) {
                auto name=entry.value(0).toString().toLower().remove('_').remove(' ');
                if (name=="timestampprecision") {
                    const auto unit=entry.value(1).toString().toLower();
                    ticksPerMillisecond=unit=="ms"?1:unit=="us"?1000:unit=="ns"?1000000:0;
                }
            }
            if (!ticksPerMillisecond) fail("无法确认 IoTDB 时间戳精度");
        }
        if (tdengine && count>1000) fail("TDengine 单次生成最多 1000 行");
        try {
            for (qint64 first=0; first<count; first+=64) {
                QVector<DataRowChange> pending;
                for (qint64 row=first; row<std::min(first+64,count); ++row) {
                    if (cancel->load()) { outcome.cancelled=true; break; }
                    DataRowChange change;
                    change.state=DataRowState::Inserted;
                    change.values=makeRow(fields,pools,driver,row,random,true,uniqueBytes);
                    for (const auto index:insertIndices) {
                        if (iotdb && table.columns[index].type=="TIMESTAMP" && !change.values[index].isNull()) {
                            const auto text=change.values[index].toString();
                            bool integer=false;
                            text.toLongLong(&integer);
                            if (!integer) {
                                const auto timestamp=QDateTime::fromString(QString(text).replace(' ','T')+'Z',Qt::ISODateWithMs);
                                if (!timestamp.isValid()) fail("请选择可转换为 UTC 时间戳的 IoTDB 生成规则");
                                const auto milliseconds=timestamp.toMSecsSinceEpoch();
                                if (milliseconds>std::numeric_limits<qint64>::max()/ticksPerMillisecond ||
                                    milliseconds<std::numeric_limits<qint64>::min()/ticksPerMillisecond)
                                    fail("时间超出 IoTDB 服务端精度可表示的范围");
                                change.values[index]=milliseconds*ticksPerMillisecond;
                            }
                        }
                        change.touched.insert(index);
                    }
                    pending << std::move(change);
                }
                if (outcome.cancelled) break;
                const auto inserted=cql?appendCqlRows(db,profile,table,pending,cancel):
                    iotdb?writeIoTDbRows(db,profile,table,pending,cancel):
                    cnos?writeCnosDbRows(db,profile,table,pending,cancel):
                    kwdbSeries?appendKwDbTimeSeries(db,profile,table,pending,cancel):writeTdengineRows(db,profile,table,pending,cancel);
                outcome.rows+=inserted.inserted;
                outcome.cancelled=inserted.cancelled;
                outcome.commitUnknown=inserted.commitUnknown;
                if (progress) progress(outcome.rows,count);
                if (!inserted.error.isEmpty() || outcome.cancelled) {
                    outcome.error=inserted.error;
                    break;
                }
            }
        } catch (const std::exception& error) {
            outcome.cancelled = cancel->load();
            if (!outcome.cancelled) outcome.error = QString::fromUtf8(error.what());
        }
        outcome.applied=!outcome.cancelled && outcome.error.isEmpty();
        outcome.partial=!outcome.applied && (outcome.rows>0 || outcome.commitUnknown);
        outcome.report=quesail::trText(QString("已确认生成并写入 %1 行。")).arg(outcome.rows);
        if (outcome.partial) outcome.error=outcome.report+"\n"+outcome.error;
        return;
    }
    const bool phoenix=driver==K::Phoenix;
    if (phoenix && (table.node.key.isEmpty() || primaryKeyColumns(table).isEmpty()))
        fail("Phoenix 数据生成需要已启用 Omid 且具有完整行键的基表。");
    if (phoenix)
        for (const auto key:primaryKeyColumns(table))
            if (!insertIndices.contains(key)) fail(quesail::trText(QStringLiteral("请为 Phoenix 行键配置生成值：%1")).arg(table.columns[key].name));
    const QString prefix = (phoenix?"UPSERT INTO ":"INSERT INTO ") + tableName;
    if (insertColumns.isEmpty() && (usesOracleSql(driver) || usesSchemaOnlyJdbc(driver) ||
                                     driver==K::ManticoreSearch || driver==K::QuestDb || driver==K::Ignite3 || driver==K::Ignite2 || driver==K::RisingWave))
        fail("此引擎至少需要一列显式值才能使用本工具写入");
    const bool snowflake=driver==K::Snowflake;
    const auto header = prefix + " (" + insertColumns.join(", ") + (snowflake ? ") SELECT " : ") VALUES ");
    const int batchSize = generationBatchSize(driver, int(insertIndices.size()), warehouse, trino, snowflake, phoenix);
    bool preparedBatchSupported = supportsPreparedBatchGeneration(driver, int(insertIndices.size()), warehouse, trino, phoenix);
    const bool singleRowFallbackOnly = usesOracleSql(driver) || usesSchemaOnlyJdbc(driver) || snowflake || driver == K::Teradata || driver == K::Access || phoenix;
    QStringList prepMarkers; if (preparedBatchSupported) for (const int idx : insertIndices) prepMarkers << preparedBatchMarker(driver, fields[idx].type.family == Family::Date, fields[idx].type.family == Family::DateTime, fields[idx].type.timeZone, usesPostgresJdbcBindings(driver) ? parameter(1, driver, fields[idx].type, *fields[idx].definition, true) : QString{});
    const QString preparedBatchSql = preparedBatchSupported ? buildPreparedBatchInsertSql(driver, prefix, insertColumns, prepMarkers) : QString{};
    CompositeUniqueTracker uniqueTracker(uniqueSpecs, driver);
    uniqueTracker.preloadExistingBaselines(db, profile, table, insertIndices, sequenceAutoCols, cancel, inTransaction);
    const auto buildRowSql = [&](const QVector<QVariant>& values, int argOffset, QVector<QVariant>& rowArgs) -> QString {
        QStringList markers;
        for (const int index : insertIndices) {
            auto value = values[index];
            if (hasOlapWorkbench(driver)) markers << olapValue(value,fields[index].definition->type);
            else if (phoenix) markers << phoenixScalarSql(value,fields[index].definition->type);
            else if (driver==K::Databend) markers << databendScalar(value,fields[index].definition->type);
            else if (driver==K::ClickHouse) markers << clickHouseCachedValue(value,fields[index].definition->type);
            else if (warehouse) markers << warehouseValueSql(value,*fields[index].definition);
            else if (driver==K::ManticoreSearch) markers << manticoreValue(value,*fields[index].definition);
            else if (driver==K::QuestDb) {
                if (value.userType()==QMetaType::QByteArray || fields[index].definition->type=="BINARY") fail("QuestDB 的 PGWire 不能生成二进制字段");
                markers << bindDataColumn(rowArgs,value,driver,*fields[index].definition);
            } else if (trino || isH2Family(driver) || driver==K::HsqlDb || driver==K::Derby || driver==K::Ignite3 || driver==K::Ignite2 || driver==K::KwDb || isStreamingSql(driver) || isInterSystems(driver) || driver==K::Access || isSpanner(driver) || driver==K::Vertica || driver==K::Teradata || driver==K::Exasol || driver==K::GBase8a)
                markers << bindDataColumn(rowArgs,value,driver,*fields[index].definition);
            else if (driver == K::SQLServer) markers << literal(value, driver);
            else if (snowflake || (driver == K::OceanBaseOracle && fields[index].type.family == Family::Decimal) || (usesSchemaOnlyJdbc(driver) && fields[index].type.family != Family::Date && fields[index].type.family != Family::DateTime))
                markers << bindDataColumn(rowArgs, value, driver, *fields[index].definition);
            else { markers << parameter(argOffset + int(rowArgs.size()) + 1, driver, fields[index].type, *fields[index].definition, value.isValid() && !value.isNull()); rowArgs << std::move(value); }
        }
        return warehouse ? "SELECT "+markers.join(", ") : snowflake ? markers.join(",") : "("+markers.join(",")+")";
    };
    QVector<PendingGeneratedRow> pendingBatch;
    int batchArgCount = 0; qsizetype batchBytes = 0; qint64 rowsSinceCommit = 0; qint64 nextRetryOrdinal = count;
    const bool useBatchCommit = commitAndReopenTx && inTransaction && task.generation.commitMode == GenerationCommitMode::BatchCommit;
    const qint64 commitEvery = std::max(1, task.generation.batchCommitRows);
    QElapsedTimer elapsed; elapsed.start();
    BatchFlushContext flushCtx;
    flushCtx.db = &db; flushCtx.driver = driver; flushCtx.insertPrefix = prefix; flushCtx.headerSql = header; flushCtx.preparedBatchSql = preparedBatchSql; flushCtx.insertColumns = insertColumns;
    flushCtx.warehouse = warehouse; flushCtx.trino = trino; flushCtx.snowflake = snowflake; flushCtx.emptyInsert = insertIndices.isEmpty();
    flushCtx.inTransaction = inTransaction; flushCtx.singleRowFallbackOnly = singleRowFallbackOnly; flushCtx.preparedBatchSupported = &preparedBatchSupported;
    flushCtx.conflictPolicy = task.generation.conflictPolicy; flushCtx.maxRowRetries = task.generation.maxRowRetries;
    flushCtx.uniqueTracker = &uniqueTracker; flushCtx.outcome = &outcome; flushCtx.cancel = &cancel; flushCtx.beginWrite = beginWrite;
    flushCtx.nextRetryOrdinal = &nextRetryOrdinal;
    flushCtx.formatSingleRow = [&](const QVector<QVariant>& raw, qint64 ord) {
        PendingGeneratedRow pr; pr.rowOrdinal = ord; pr.rawValues = raw; pr.tupleSql = buildRowSql(pr.rawValues, 0, pr.boundArgs); return pr;
    };
    flushCtx.buildRetryRow = [&](qint64 ord) { return flushCtx.formatSingleRow(makeRow(fields, pools, driver, ord, random, true, uniqueBytes, &uniqueTracker), ord); };
    const auto flush = [&] {
        if (pendingBatch.isEmpty()) return;
        const qint64 prevRows = outcome.rows;
        if (insertIndices.isEmpty() && (driver == K::TdSql || driver==K::DatabricksSql || snowflake || driver==K::Vertica || driver==K::Teradata || driver==K::Exasol || driver==K::GBase8a)) {
            const auto column = std::find_if(table.columns.cbegin(),table.columns.cend(),[](const auto& candidate) { return candidate.generatedExpression.isEmpty() && candidate.generation.isEmpty(); });
            if (column == table.columns.cend()) fail("无法确定可使用默认值的字段。");
            execute(db,prefix + " (" + quoteIdentifier(column->name,driver) + ") VALUES (DEFAULT)",cancel);
            outcome.rows += int(pendingBatch.size()); pendingBatch.clear();
        } else flushBatchWithConflictRecovery(flushCtx, pendingBatch);
        rowsSinceCommit += (outcome.rows - prevRows); batchArgCount = 0; batchBytes = 0;
        if (useBatchCommit && rowsSinceCommit >= commitEvery) { commitAndReopenTx(); rowsSinceCommit = 0; }
        if (progress && (elapsed.elapsed() >= 500 || outcome.rows == count)) { progress(outcome.rows, count); elapsed.restart(); }
    };
    const bool hasSelfRefEmpty = std::any_of(pools.begin(), pools.end(), [](const ForeignPool& pool) { return pool.selfReferencing && pool.rows.isEmpty(); });
    const qint64 selfRefRootCount = hasSelfRefEmpty ? std::max<qint64>(1, std::min<qint64>(count / 5, 32)) : 0;
    const auto loadSelfRefPools = [&] {
        const auto lim = QString::number(referencePoolLimit);
        for (auto& pool : pools) {
            if (!pool.selfReferencing || !pool.rows.isEmpty() || pool.referenceColumnNames.isEmpty()) continue;
            QStringList preds; for (const auto& c : pool.referenceColumnNames) preds << c + " IS NOT NULL";
            QString sql = (driver == K::SQLServer ? "SELECT TOP (" + lim + ") " : QString("SELECT ")) + pool.referenceColumnNames.join(", ") + " FROM " + tableName + " WHERE " + preds.join(" AND ") + " ORDER BY " + pool.referenceColumnNames.join(", ");
            if (usesOracleSql(driver) || usesSchemaOnlyJdbc(driver)) sql = "SELECT * FROM (" + sql + ") WHERE ROWNUM <= " + lim;
            else if (driver != K::SQLServer) sql += " LIMIT " + lim;
            pool.rows = execute(db, sql, cancel).rows;
        }
    };
    const bool prepTypedBind = snowflake || isH2Family(driver) || driver==K::HsqlDb || driver==K::Derby || driver==K::Vertica || driver==K::Teradata || driver==K::Exasol || driver==K::GBase8a || usesSchemaOnlyJdbc(driver);
    if (!phoenix && !warehouse && !trino && task.generation.engineMode != GenerationEngineMode::Standard) {
        TurboGenerationContext turboCtx;
        turboCtx.db = &db; turboCtx.profile = &profile; turboCtx.table = &table; turboCtx.rules = &task.generationRules;
        turboCtx.driver = driver; turboCtx.totalRows = count; turboCtx.seed = task.generation.seed;
        turboCtx.insertColumns = insertColumns; turboCtx.insertIndices = insertIndices;
        turboCtx.engineMode = task.generation.engineMode; turboCtx.parallelWorkers = task.generation.parallelWorkers;
        turboCtx.fastLoadSessionOptions = task.generation.fastLoadSessionOptions;
        turboCtx.inTransaction = inTransaction; turboCtx.singleTransaction = (task.generation.commitMode == GenerationCommitMode::SingleTransaction);
        turboCtx.hasForeignRule = std::any_of(fields.cbegin(), fields.cend(), [](const Field& f) { return f.rule.kind == QLatin1String("foreign"); });
        turboCtx.hasSelfReference = std::any_of(pools.cbegin(), pools.cend(), [](const ForeignPool& p) { return p.selfReferencing; });
        turboCtx.hasDynamicSequenceRule = !sequenceAutoCols.isEmpty();
        turboCtx.cancel = &cancel; turboCtx.progress = &progress; turboCtx.beginWrite = beginWrite;
        turboCtx.generateRow = [&](qint64 ord, Random& rng) { qsizetype tb = 0; return makeRow(fields, pools, driver, ord, rng, true, tb, nullptr); };
        const auto turbo = tryRunTurboGeneration(turboCtx, [&](const ConnectionProfile& sp, const TableDefinition&, qint64 start, qint64 shardCount, quint64 sseed, bool, const Cancellation& tok, std::atomic<qint64>& sharedDone, qint64& outIns) {
            auto sc = connectDatabase(sp); Random srng(sseed); bool pbs = preparedBatchSupported; qsizetype sb = 0;
            QVector<PendingGeneratedRow> sbatch; TableTaskResult sres; qint64 snext = start + shardCount;
            BatchFlushContext sctx = flushCtx; sctx.db = sc.get(); sctx.outcome = &sres; sctx.cancel = &tok; sctx.uniqueTracker = nullptr; sctx.preparedBatchSupported = &pbs; sctx.nextRetryOrdinal = &snext; sctx.inTransaction = false; sctx.beginWrite = {};
            sctx.conflictPolicy = task.generation.conflictPolicy;
            sctx.formatSingleRow = [&](const QVector<QVariant>& raw, qint64 ord) { PendingGeneratedRow pr; pr.rowOrdinal = ord; pr.rawValues = raw; pr.tupleSql = buildRowSql(pr.rawValues, 0, pr.boundArgs); return pr; };
            sctx.buildRetryRow = [&](qint64 ord) { return sctx.formatSingleRow(makeRow(fields, pools, driver, ord, srng, true, sb, nullptr), ord); };
            for (qint64 i = 0; i < shardCount && !tok->load(); ++i) {
                PendingGeneratedRow pr; pr.rowOrdinal = start + i; pr.rawValues = makeRow(fields, pools, driver, pr.rowOrdinal, srng, true, sb, nullptr);
                if (pbs && !preparedBatchSql.isEmpty()) for (const int idx : insertIndices) if (!appendPreparedBatchArg(driver, prepTypedBind, fields[idx].type.family == Family::Date || fields[idx].type.family == Family::DateTime, fields[idx].type.family == Family::Decimal, pr.rawValues[idx], *fields[idx].definition, pr.preparedArgs)) { pr.preparedArgs.clear(); break; }
                if (!pbs || pr.preparedArgs.isEmpty() || batchSize == 1 || singleRowFallbackOnly) pr.tupleSql = buildRowSql(pr.rawValues, int(sbatch.size()) * int(insertIndices.size()), pr.boundArgs);
                sbatch << std::move(pr);
                if (int(sbatch.size()) >= batchSize) { const qint64 pv = sres.rows; flushBatchWithConflictRecovery(sctx, sbatch); sharedDone.fetch_add(sres.rows - pv); }
            }
            if (!sbatch.isEmpty()) { const qint64 pv = sres.rows; flushBatchWithConflictRecovery(sctx, sbatch); sharedDone.fetch_add(sres.rows - pv); }
            outIns = sres.rows;
        });
        if (turbo.handled) { outcome.rows = turbo.rowsInserted; outcome.cancelled = cancel && cancel->load(); outcome.report = turbo.report; return; }
    }
    for (qint64 row = 0; row < count; ++row) {
        if (cancel->load()) fail("操作已停止");
        if (hasSelfRefEmpty && row == selfRefRootCount) { flush(); loadSelfRefPools(); }
        auto values = makeRow(fields, pools, driver, row, random, true, uniqueBytes, &uniqueTracker);
        qsizetype bytes = 0;
        for (const int index : insertIndices) { const auto& v = values[index]; bytes += (v.userType() == QMetaType::QByteArray ? v.toByteArray().size() : v.toString().size() * 2) + 24; }
        if (bytes > batchBytesLimit) fail("生成的单行数据超过写入内存上限");
        if (pendingBatch.size() >= batchSize || batchBytes + bytes > batchBytesLimit) {
            if (warehouse || trino || driver==K::RisingWave) fail("生成数据超出单条写入上限。");
            flush();
        }
        if (phoenix) requirePhoenixNewRow(db,profile,table,values,cancel);
        PendingGeneratedRow pr; pr.rowOrdinal = row; pr.rawValues = std::move(values);
        if (preparedBatchSupported && !preparedBatchSql.isEmpty())
            for (const int idx : insertIndices) if (!appendPreparedBatchArg(driver, prepTypedBind, fields[idx].type.family == Family::Date || fields[idx].type.family == Family::DateTime, fields[idx].type.family == Family::Decimal, pr.rawValues[idx], *fields[idx].definition, pr.preparedArgs)) { pr.preparedArgs.clear(); break; }
        if (!preparedBatchSupported || pr.preparedArgs.isEmpty() || batchSize == 1 || singleRowFallbackOnly) pr.tupleSql = buildRowSql(pr.rawValues, batchArgCount, pr.boundArgs);
        batchArgCount += int(pr.boundArgs.size()); batchBytes += bytes;
        if (warehouse) { batchBytes += pr.tupleSql.toUtf8().size() - bytes; if (batchBytes > (driver==K::Databend?384*1024:8*1024*1024)) fail("生成数据超出单条写入上限。"); }
        pendingBatch << std::move(pr);
    }
    flush();
    outcome.report = formatGenerationSummaryReport(outcome.rows, outcome.conflictRetries, outcome.skippedRows);
}
}

QString clampGeneratedTextForColumn(const QString& text, const TableColumn& column, DatabaseKind kind) {
    const auto type = generation::fieldType(column, kind);
    if (type.width <= 0)
        return text;

    if (type.widthInBytes) {
        int bytes = 0;
        int pos = 0;
        const int n = text.size();
        while (pos < n) {
            const QChar ch = text.at(pos);
            const bool isSurrogate = ch.isHighSurrogate() && pos + 1 < n && text.at(pos + 1).isLowSurrogate();
            const int step = isSurrogate ? 2 : 1;
            const int charBytes = isSurrogate ? 4 : (ch.unicode() < 0x80 ? 1 : (ch.unicode() < 0x800 ? 2 : 3));
            if (bytes + charBytes > type.width)
                break;
            bytes += charBytes;
            pos += step;
        }
        return text.left(pos);
    }

    int codePoints = 0;
    int pos = 0;
    const int n = text.size();
    while (pos < n && codePoints < type.width) {
        const QChar ch = text.at(pos);
        const bool isSurrogate = ch.isHighSurrogate() && pos + 1 < n && text.at(pos + 1).isLowSurrogate();
        pos += isSurrogate ? 2 : 1;
        ++codePoints;
    }
    return text.left(pos);
}

QStringList orderTablesForDataGeneration(const QVector<TableDefinition>& tables, bool caseSensitive) {
    const auto order = orderTablesForSqlExport(tables, caseSensitive);
    QStringList names;
    names.reserve(order.orderedIndices.size());
    for (int idx : order.orderedIndices)
        names.append(tables.at(idx).node.object);
    return names;
}

QString generateQuickUuid(QuickUuidVersion version, qint64 epochMsOverride) {
    if (version == QuickUuidVersion::V4)
        return QUuid::createUuid().toString(QUuid::WithoutBraces);

    const quint64 ms = static_cast<quint64>(
        epochMsOverride >= 0 ? epochMsOverride : QDateTime::currentMSecsSinceEpoch());
    QByteArray b(16, Qt::Uninitialized);
    b[0] = static_cast<char>((ms >> 40) & 0xFF);
    b[1] = static_cast<char>((ms >> 32) & 0xFF);
    b[2] = static_cast<char>((ms >> 24) & 0xFF);
    b[3] = static_cast<char>((ms >> 16) & 0xFF);
    b[4] = static_cast<char>((ms >> 8) & 0xFF);
    b[5] = static_cast<char>(ms & 0xFF);

    const quint32 r1 = QRandomGenerator::system()->generate();
    const quint32 r2 = QRandomGenerator::system()->generate();
    const quint32 r3 = QRandomGenerator::system()->generate();
    b[6] = static_cast<char>(((r1 >> 24) & 0x0F) | 0x70);
    b[7] = static_cast<char>((r1 >> 16) & 0xFF);
    b[8] = static_cast<char>(((r1 >> 8) & 0x3F) | 0x80);
    b[9] = static_cast<char>(r1 & 0xFF);
    b[10] = static_cast<char>((r2 >> 24) & 0xFF);
    b[11] = static_cast<char>((r2 >> 16) & 0xFF);
    b[12] = static_cast<char>((r2 >> 8) & 0xFF);
    b[13] = static_cast<char>(r2 & 0xFF);
    b[14] = static_cast<char>((r3 >> 24) & 0xFF);
    b[15] = static_cast<char>((r3 >> 16) & 0xFF);

    const QString hex = QString::fromLatin1(b.toHex());
    return QStringLiteral("%1-%2-%3-%4-%5")
        .arg(hex.mid(0, 8), hex.mid(8, 4), hex.mid(12, 4), hex.mid(16, 4), hex.mid(20, 12));
}

QString formatQuickTimestampLiteral(const QDateTime& utcDateTime,
                                    DatabaseKind kind,
                                    bool dateOnly) {
    if (!utcDateTime.isValid())
        return {};
    const QDateTime utc = utcDateTime.toUTC();
    if (dateOnly) {
        const QString d = utc.toString(QStringLiteral("yyyy-MM-dd"));
        if (usesOracleSql(kind) || usesPostgresCompatibleSql(kind) || kind == DatabaseKind::PostgreSQL)
            return QStringLiteral("DATE '%1'").arg(d);
        return QStringLiteral("'%1'").arg(d);
    }

    const QString ts = utc.toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
    if (usesOracleSql(kind))
        return QStringLiteral("TO_TIMESTAMP('%1', 'YYYY-MM-DD HH24:MI:SS')").arg(ts);
    if (usesPostgresCompatibleSql(kind) || kind == DatabaseKind::PostgreSQL)
        return QStringLiteral("TIMESTAMP '%1'").arg(ts);
    return QStringLiteral("'%1'").arg(ts);
}
}
