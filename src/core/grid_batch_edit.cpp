// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/grid_batch_edit.hpp"

#include "quesail/catalog.hpp"
#include "quesail/i18n.hpp"

#include <QDate>
#include <QDateTime>
#include <QRegularExpression>
#include <QTimeZone>
#include <QUuid>
#include <cmath>
#include <limits>

namespace quesail {
namespace {

bool isNullVariant(const QVariant &value) {
    return !value.isValid() || value.isNull();
}

bool isIntegerVariantType(int type) {
    return type == QMetaType::Int || type == QMetaType::UInt ||
           type == QMetaType::LongLong || type == QMetaType::ULongLong ||
           type == QMetaType::Short || type == QMetaType::UShort ||
           type == QMetaType::SChar || type == QMetaType::UChar;
}

bool isNumericVariantType(int type) {
    return isIntegerVariantType(type) || type == QMetaType::Float || type == QMetaType::Double;
}

bool variantsEqualForBatchDiff(const QVariant &before, const QVariant &after) {
    const bool beforeNull = isNullVariant(before);
    const bool afterNull = isNullVariant(after);
    if (beforeNull && afterNull)
        return true;
    if (beforeNull != afterNull)
        return false;

    const int beforeType = before.userType();
    const int afterType = after.userType();
    if (beforeType == QMetaType::QByteArray && afterType == QMetaType::QByteArray)
        return before.toByteArray() == after.toByteArray();
    if (beforeType == QMetaType::QByteArray || afterType == QMetaType::QByteArray)
        return false;
    if (isIntegerVariantType(beforeType) && isIntegerVariantType(afterType))
        return before.toLongLong() == after.toLongLong();
    if (isNumericVariantType(beforeType) && isNumericVariantType(afterType))
        return std::abs(before.toDouble() - after.toDouble()) < 1e-12;
    return before.toString() == after.toString();
}

bool usesFetchFirstOneRow(DatabaseKind dialect) {
    return usesOracleSql(dialect) ||
           dialect == DatabaseKind::Db2 ||
           dialect == DatabaseKind::Derby ||
           dialect == DatabaseKind::Firebird ||
           dialect == DatabaseKind::Dameng ||
           dialect == DatabaseKind::YashanDb ||
           dialect == DatabaseKind::SunDb ||
           dialect == DatabaseKind::Oscar ||
           dialect == DatabaseKind::XuguDb;
}

QString stripLeadingWhereKeyword(const QString &filterSql) {
    QString trimmed = filterSql.trimmed();
    static const QRegularExpression leadingWhereRe(
        QStringLiteral("^WHERE\\s+"),
        QRegularExpression::CaseInsensitiveOption);
    trimmed.remove(leadingWhereRe);
    return trimmed.trimmed();
}

QString qualifiedFkTableName(const QString &schema, const QString &table, DatabaseKind dialect) {
    const QString quotedTable = quoteIdentifier(table, dialect);
    if (schema.isEmpty())
        return quotedTable;
    return quoteIdentifier(schema, dialect) + QLatin1Char('.') + quotedTable;
}

bool parseDateSequenceStart(const GridBatchEditOptions &opts,
                            QDateTime &outStart,
                            bool &outHasTime,
                            QString &outError) {
    const QString trimmed = opts.dateStartIso.trimmed();
    if (trimmed.isEmpty()) {
        outStart = opts.useUtcTimestamp ? QDateTime::currentDateTimeUtc() : QDateTime::currentDateTime();
        outHasTime = opts.dateStepHours;
        return true;
    }

    const bool textHasTime = trimmed.contains(QLatin1Char('T')) || trimmed.contains(QLatin1Char(' '));
    if (textHasTime) {
        QDateTime dt = QDateTime::fromString(trimmed, Qt::ISODateWithMs);
        if (!dt.isValid())
            dt = QDateTime::fromString(trimmed, Qt::ISODate);
        if (!dt.isValid())
            dt = QDateTime::fromString(trimmed, QStringLiteral("yyyy-MM-dd HH:mm:ss"));
        if (!dt.isValid()) {
            outError = quesail::trText(QStringLiteral("起始日期时间格式无效，请使用 ISO-8601 格式"));
            return false;
        }
        outStart = dt;
        outHasTime = true;
        return true;
    }

    const QDate date = QDate::fromString(trimmed, Qt::ISODate);
    if (!date.isValid()) {
        outError = quesail::trText(QStringLiteral("起始日期格式无效，请使用 YYYY-MM-DD 格式"));
        return false;
    }
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
    outStart = opts.useUtcTimestamp
        ? QDateTime(date, QTime(0, 0, 0), QTimeZone(QTimeZone::UTC))
        : QDateTime(date, QTime(0, 0, 0));
#else
    outStart = opts.useUtcTimestamp
        ? QDateTime(date, QTime(0, 0, 0), Qt::UTC)
        : QDateTime(date, QTime(0, 0, 0));
#endif
    outHasTime = opts.dateStepHours;
    return true;
}

} // namespace

QString gridBatchEditModeLabel(GridBatchEditMode mode) {
    switch (mode) {
    case GridBatchEditMode::SetLiteral:
        return quesail::trText(QStringLiteral("统一设为固定值"));
    case GridBatchEditMode::SetNull:
        return quesail::trText(QStringLiteral("设为 NULL"));
    case GridBatchEditMode::FindReplace:
        return quesail::trText(QStringLiteral("查找并替换"));
    case GridBatchEditMode::PrefixSuffix:
        return quesail::trText(QStringLiteral("添加前缀或后缀"));
    case GridBatchEditMode::CaseTransform:
        return quesail::trText(QStringLiteral("大小写与空白转换"));
    case GridBatchEditMode::FillNumberSequence:
        return quesail::trText(QStringLiteral("填充数字序列"));
    case GridBatchEditMode::FillDateSequence:
        return quesail::trText(QStringLiteral("填充日期序列"));
    case GridBatchEditMode::FillUuid:
        return quesail::trText(QStringLiteral("填充 UUID"));
    case GridBatchEditMode::FillCurrentTimestamp:
        return quesail::trText(QStringLiteral("填充当前时间戳"));
    }
    return quesail::trText(QStringLiteral("统一设为固定值"));
}

GridBatchEditPlan computeGridBatchEditPlan(const QVector<GridBatchCellInput> &cells,
                                           const GridBatchEditOptions &opts,
                                           DatabaseKind dialect) {
    (void)dialect;
    GridBatchEditPlan plan;

    if (cells.isEmpty())
        return plan;

    QRegularExpression compiledRegex;
    if (opts.mode == GridBatchEditMode::FindReplace) {
        if (opts.findText.isEmpty()) {
            plan.error = quesail::trText(QStringLiteral("查找内容不能为空"));
            return plan;
        }
        if (opts.useRegex) {
            const auto patternOptions = opts.caseSensitive
                ? QRegularExpression::NoPatternOption
                : QRegularExpression::CaseInsensitiveOption;
            compiledRegex = QRegularExpression(opts.findText, patternOptions);
            if (!compiledRegex.isValid()) {
                plan.error = quesail::trText(QStringLiteral("正则表达式无效：%1"))
                                 .arg(compiledRegex.errorString());
                return plan;
            }
        }
    }

    if (opts.mode == GridBatchEditMode::FillNumberSequence) {
        if (!std::isfinite(opts.numberStart) || !std::isfinite(opts.numberStep)) {
            plan.error = quesail::trText(QStringLiteral("数字序列的起始值或步长无效"));
            return plan;
        }
    }

    QDateTime dateStart;
    bool dateHasTime = false;
    if (opts.mode == GridBatchEditMode::FillDateSequence) {
        if (!parseDateSequenceStart(opts, dateStart, dateHasTime, plan.error))
            return plan;
    }

    QString timestampText;
    if (opts.mode == GridBatchEditMode::FillCurrentTimestamp) {
        const QDateTime now = opts.useUtcTimestamp
            ? QDateTime::currentDateTimeUtc()
            : QDateTime::currentDateTime();
        timestampText = opts.useUtcTimestamp
            ? now.toString(Qt::ISODate)
            : now.toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
    }

    const int maxCells = qMax(0, opts.maxCells);
    const int count = qMin(int(cells.size()), maxCells);
    plan.truncated = int(cells.size()) > maxCells;
    plan.diffs.reserve(count);

    for (int i = 0; i < count; ++i) {
        const GridBatchCellInput &cell = cells.at(i);
        GridBatchCellDiff diff;
        diff.row = cell.row;
        diff.column = cell.column;
        diff.columnName = cell.columnName;
        diff.beforeValue = cell.currentValue;
        diff.afterValue = cell.currentValue;

        switch (opts.mode) {
        case GridBatchEditMode::SetLiteral:
            diff.afterValue = QVariant(opts.literalValue);
            break;

        case GridBatchEditMode::SetNull:
            diff.afterValue = QVariant();
            break;

        case GridBatchEditMode::FindReplace:
            if (isNullVariant(cell.currentValue) ||
                cell.currentValue.userType() == QMetaType::QByteArray) {
                diff.skipped = true;
            } else {
                QString text = cell.currentValue.toString();
                if (opts.useRegex) {
                    text.replace(compiledRegex, opts.replaceText);
                } else {
                    const Qt::CaseSensitivity cs = opts.caseSensitive
                        ? Qt::CaseSensitive
                        : Qt::CaseInsensitive;
                    text.replace(opts.findText, opts.replaceText, cs);
                }
                diff.afterValue = QVariant(text);
            }
            break;

        case GridBatchEditMode::PrefixSuffix:
            if (isNullVariant(cell.currentValue) ||
                cell.currentValue.userType() == QMetaType::QByteArray) {
                diff.skipped = true;
            } else {
                diff.afterValue = QVariant(opts.prefix + cell.currentValue.toString() + opts.suffix);
            }
            break;

        case GridBatchEditMode::CaseTransform:
            if (isNullVariant(cell.currentValue) ||
                cell.currentValue.userType() == QMetaType::QByteArray) {
                diff.skipped = true;
            } else {
                const QString raw = cell.currentValue.toString();
                switch (opts.caseTransform) {
                case GridCaseTransform::Upper:
                    diff.afterValue = QVariant(raw.toUpper());
                    break;
                case GridCaseTransform::Lower:
                    diff.afterValue = QVariant(raw.toLower());
                    break;
                case GridCaseTransform::Trim:
                    diff.afterValue = QVariant(raw.trimmed());
                    break;
                }
            }
            break;

        case GridBatchEditMode::FillNumberSequence: {
            const double val = opts.numberStart + static_cast<double>(i) * opts.numberStep;
            if (!std::isfinite(val)) {
                diff.skipped = true;
            } else if (opts.numberIntegerFormat) {
                const double rounded = std::round(val);
                const double minInt = static_cast<double>(std::numeric_limits<qint64>::min());
                const double maxInt = static_cast<double>(std::numeric_limits<qint64>::max());
                if (rounded >= minInt && rounded < maxInt) {
                    diff.afterValue = QVariant(static_cast<qlonglong>(rounded));
                } else {
                    diff.afterValue = QVariant(val);
                }
            } else {
                diff.afterValue = QVariant(val);
            }
            break;
        }

        case GridBatchEditMode::FillDateSequence: {
            const qint64 offset = static_cast<qint64>(i) * static_cast<qint64>(opts.dateStepAmount);
            const QDateTime dt = opts.dateStepHours
                ? dateStart.addSecs(offset * 3600LL)
                : dateStart.addDays(offset);
            if (!dt.isValid()) {
                diff.skipped = true;
            } else if (dateHasTime) {
                diff.afterValue = QVariant(dt.toString(QStringLiteral("yyyy-MM-dd HH:mm:ss")));
            } else {
                diff.afterValue = QVariant(dt.date().toString(QStringLiteral("yyyy-MM-dd")));
            }
            break;
        }

        case GridBatchEditMode::FillUuid:
            diff.afterValue = QVariant(QUuid::createUuid().toString(QUuid::WithoutBraces));
            break;

        case GridBatchEditMode::FillCurrentTimestamp:
            diff.afterValue = QVariant(timestampText);
            break;
        }

        if (diff.skipped) {
            ++plan.skippedCount;
            diff.changed = false;
        } else {
            diff.changed = !variantsEqualForBatchDiff(diff.beforeValue, diff.afterValue);
            if (diff.changed)
                ++plan.changedCount;
        }

        plan.diffs.append(diff);
    }

    return plan;
}

QString buildFkInlinePreviewSql(const FkJumpTarget &target, DatabaseKind dialect) {
    const QString table = target.targetTable.trimmed();
    if (table.isEmpty())
        return {};

    const QString qualified = qualifiedFkTableName(target.targetSchema.trimmed(), table, dialect);
    const QString predicate = stripLeadingWhereKeyword(target.filterSql);
    const QString whereClause = predicate.isEmpty()
        ? QString()
        : QStringLiteral(" WHERE ") + predicate;

    if (dialect == DatabaseKind::SQLServer || dialect == DatabaseKind::Access)
        return QStringLiteral("SELECT TOP 1 * FROM %1%2").arg(qualified, whereClause);
    if (usesFetchFirstOneRow(dialect))
        return QStringLiteral("SELECT * FROM %1%2 FETCH FIRST 1 ROW ONLY").arg(qualified, whereClause);
    return QStringLiteral("SELECT * FROM %1%2 LIMIT 1").arg(qualified, whereClause);
}

QVector<FkPreviewField> formatFkPreviewSummary(const QueryResult &result,
                                               int maxFields,
                                               int maxValueChars) {
    QVector<FkPreviewField> fields;
    if (result.columns.isEmpty() || result.rows.isEmpty() || maxFields <= 0)
        return fields;

    const auto &firstRow = result.rows.at(0);
    const int fieldCount = qMin(int(result.columns.size()), maxFields);
    fields.reserve(fieldCount);

    for (int col = 0; col < fieldCount; ++col) {
        FkPreviewField field;
        field.name = result.columns.at(col);
        const QVariant value = (col < int(firstRow.size())) ? firstRow.at(col) : QVariant();

        if (isNullVariant(value)) {
            field.isNull = true;
            field.displayValue = QStringLiteral("NULL");
        } else if (value.userType() == QMetaType::QByteArray) {
            const QByteArray bytes = value.toByteArray();
            field.displayValue = quesail::trText(QStringLiteral("<BLOB %1 字节>"))
                                     .arg(int(bytes.size()));
        } else {
            QString text = value.toString();
            text.replace(QStringLiteral("\r\n"), QStringLiteral(" "));
            text.replace(QLatin1Char('\r'), QLatin1Char(' '));
            text.replace(QLatin1Char('\n'), QLatin1Char(' '));
            if (maxValueChars > 0 && int(text.size()) > maxValueChars) {
                const int keep = qMax(0, maxValueChars - 1);
                text = text.left(keep) + QChar(0x2026);
            }
            field.displayValue = text;
        }

        fields.append(field);
    }

    return fields;
}

} // namespace quesail
