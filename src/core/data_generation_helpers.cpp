// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "generation_rules.hpp"
#include "quesail/data_edit.hpp"
#include "quesail/data_generation.hpp"
#include "quesail/i18n.hpp"

#include <QJsonObject>
#include <optional>

namespace quesail {
namespace {

bool isSqliteRowIdColumn(const TableDefinition &table, const TableColumn &column, DatabaseKind kind) {
    return kind == DatabaseKind::SQLite && !table.withoutRowid && column.primaryKey == 1 &&
           column.type.compare(QStringLiteral("INTEGER"), Qt::CaseInsensitive) == 0 &&
           primaryKeyColumns(table).size() == 1;
}

} // namespace

QString validateGenerationFieldRule(const TableDefinition &table,
                                    const TableColumn &column,
                                    DatabaseKind driver,
                                    const QJsonObject &ruleConfig) {
    try {
        const auto type = generation::fieldType(column, driver);
        const auto bounds = type.family == generation::Family::Integer
            ? generation::checkBounds(table, column.name, generation::integerBounds(type, driver),
                                      column.domainCheckExpression)
            : generation::IntegerBounds{};
        std::optional<generation::IntegerBounds> decBounds;
        if (type.family == generation::Family::Decimal) {
            const int scale = generation::decimalScale(type);
            decBounds = generation::decimalCheckBounds(
                table, column.name, scale, generation::decimalBounds(type, scale),
                column.domainCheckExpression);
        }
        const auto rule = generation::prepareRule(column, type, driver, bounds, ruleConfig, {}, decBounds);
        const bool omitted = !rule.generate && rule.kind != QLatin1String("foreign");
        if (omitted && !column.nullable && column.defaultExpression.isEmpty() &&
            !generation::readOnlyColumn(column) && !isSqliteRowIdColumn(table, column, driver)) {
            return quesail::trText(QStringLiteral("非空字段没有数据库默认值，请指定生成规则：%1")).arg(column.name);
        }
        if (rule.kind == QLatin1String("auto")) {
            const QString mode = ruleConfig.value(QStringLiteral("value")).toString().trimmed().toLower();
            if (type.family == generation::Family::Other && mode.isEmpty())
                return quesail::trText(QStringLiteral("当前类型尚未自动识别，建议改用固定值或表达式"));
        }
        return {};
    } catch (const std::exception &e) {
        return QString::fromUtf8(e.what());
    }
}

QString describeColumnTypeForGeneration(const TableDefinition &table,
                                        const TableColumn &column,
                                        DatabaseKind driver) {
    QStringList lines;
    lines << quesail::trText(QStringLiteral("声明类型：%1")).arg(column.type);
    QStringList flags;
    flags << (column.nullable ? QStringLiteral("NULL") : QStringLiteral("NOT NULL"));
    if (column.primaryKey > 0)
        flags << QStringLiteral("PRIMARY KEY");
    if (column.autoIncrement)
        flags << QStringLiteral("AUTO_INCREMENT");
    if (!column.generatedExpression.isEmpty())
        flags << QStringLiteral("GENERATED");
    lines << flags.join(QStringLiteral(" · "));
    if (!column.defaultExpression.isEmpty())
        lines << quesail::trText(QStringLiteral("默认值：%1")).arg(column.defaultExpression);
    if (!column.resolvedBaseType.isEmpty())
        lines << quesail::trText(QStringLiteral("底层类型：%1")).arg(column.resolvedBaseType);
    if (!column.domainCheckExpression.isEmpty())
        lines << quesail::trText(QStringLiteral("域约束 CHECK：%1")).arg(column.domainCheckExpression);
    if (!column.enumValues.isEmpty()) {
        QStringList preview = column.enumValues.mid(0, 12);
        QString joined = preview.join(QStringLiteral(", "));
        if (int(column.enumValues.size()) > 12)
            joined += QStringLiteral(" ...");
        lines << quesail::trText(QStringLiteral("枚举候选值（%1 个）：%2"))
                     .arg(int(column.enumValues.size()))
                     .arg(joined);
    }
    if (!column.compositeFields.isEmpty()) {
        QStringList members;
        for (const auto &f : column.compositeFields)
            members << (f.name + QLatin1Char(' ') + f.type);
        lines << quesail::trText(QStringLiteral("复合类型成员：%1")).arg(members.join(QStringLiteral(", ")));
    }
    const QStringList checkVals = generation::checkChoiceValues(table, column.name, column.domainCheckExpression);
    if (!checkVals.isEmpty()) {
        QStringList preview = checkVals.mid(0, 12);
        QString joined = preview.join(QStringLiteral(", "));
        if (int(checkVals.size()) > 12)
            joined += QStringLiteral(" ...");
        lines << quesail::trText(QStringLiteral("CHECK 候选值：%1")).arg(joined);
    }
    const auto lenBounds = generation::checkLengthBounds(table, column.name, column.domainCheckExpression);
    if (lenBounds) {
        lines << quesail::trText(QStringLiteral("CHECK 长度范围：%1..%2"))
                     .arg(lenBounds->first)
                     .arg(lenBounds->second);
    }
    Q_UNUSED(driver);
    return lines.join(QLatin1Char('\n'));
}

} // namespace quesail
