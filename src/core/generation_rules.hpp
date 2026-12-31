#pragma once
#include "quesail/data_generation.hpp"
#include <limits>
#include <optional>
#include <random>

namespace quesail::generation {
using Random = std::mt19937_64;

enum class Family {
    Integer,
    Decimal,
    Text,
    Date,
    Time,
    DateTime,
    Boolean,
    Binary,
    Enum,
    Uuid,
    Json,
    Xml,
    Inet,
    Interval,
    Array,
    Composite,
    Set,
    Year,
    Other
};
struct FieldType {
    Family family = Family::Other;
    QString name;
    QStringList enumValues;
    QString elementType;
    QStringList setValues;
    QVector<TableColumnCompositeField> compositeFields;
    QString domainCheckExpression;
    int width = 0;
    int precision = 0;
    int scale = 0;
    bool widthInBytes = false;
    bool unsignedNumber = false;
    bool timeZone = false;
};

struct Rule {
    QString kind;
    std::function<QVariant(qint64, Random&)> generate;
    std::optional<qint64> sequenceStart;
};

struct IntegerBounds {
    qint64 min = std::numeric_limits<qint64>::min();
    qint64 max = std::numeric_limits<qint64>::max();
};

[[noreturn]] void fail(const QString&);
FieldType fieldType(const TableColumn&, DatabaseKind driver = DatabaseKind::Unknown);
bool readOnlyColumn(const TableColumn&);
bool requiresEnumRule(const TableColumn&, const FieldType&, DatabaseKind);
bool isAutoGeneratableFamily(Family);
int decimalScale(const FieldType&);
IntegerBounds decimalBounds(const FieldType&, int scale);
IntegerBounds decimalCheckBounds(const TableDefinition&, const QString& column, int scale,
                                 IntegerBounds bounds, const QString& domainCheck = {});
QString numericRuleExample(const FieldType&, std::optional<IntegerBounds> boundsOverride = {});
QString autoRuleExample(const FieldType&);
IntegerBounds integerBounds(const FieldType&, DatabaseKind);
IntegerBounds checkBounds(const TableDefinition&, const QString& column, IntegerBounds,
                          const QString& domainCheck = {});
QStringList checkChoiceValues(const TableDefinition&, const QString& column,
                              const QString& domainCheck = {});
std::optional<QPair<int, int>> checkLengthBounds(const TableDefinition&, const QString& column,
                                                 const QString& domainCheck = {});
QString semanticAutoModeForColumn(const TableColumn& column, const FieldType& type,
                                  int maxLen = 0, bool asciiOnly = false);
bool isSafeSqlCastType(const QString& typeName);
Rule prepareRule(const TableColumn&, const FieldType&, DatabaseKind, IntegerBounds, const QJsonObject&,
                 std::optional<qint64> nextId = {}, std::optional<IntegerBounds> decBoundsOverride = {});
}
